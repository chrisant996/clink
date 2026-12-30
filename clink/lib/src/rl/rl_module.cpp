// Copyright (c) 2016 Martin Ridgers
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "rl_module.h"
#include <tib.h>
#include "rl_commands.h"
#include "rl_vi_mode.h"
#include "line_buffer.h"
#include "line_state.h"
#include "matches.h"
#include "match_pipeline.h"
#include "matches_lookaside.h"
#include "word_classifier.h"
#include "word_classifications.h"
#include "popup.h"
#include "textlist_impl.h"
#include "char_reader_impl.h"
#include "match_colors.h"
#include "display_matches.h"
#include "display_readline.h"
#include "clink_ctrlevent.h"
#include "clink_signal.h"
#include "sticky_search.h"
#include "line_editor_integration.h"
#include "rl_integration.h"
#include "suggestions.h"
#include "slash_translation.h"
#include "host_callbacks.h"

#include <core/base.h>
#include <core/os.h>
#include <core/path.h>
#include <core/str_compare.h>
#include <core/str_hash.h>
#include <core/str_unordered_set.h>
#include <core/settings.h>
#include <core/log.h>
#include <core/debugheap.h>
#include <terminal/ecma48_iter.h>
#include <terminal/wcwidth.h>
#include <terminal/terminal.h>          // for find_key_name()
#include <terminal/terminal_in.h>
#include <terminal/terminal_helpers.h>
#include <terminal/terminal_host.h>
#include <terminal/key_dispatcher.h>
#include <terminal/key_tester.h>
#include <terminal/screen_buffer.h>
#include <terminal/scroll.h>

#include <signal.h>
#include <unordered_set>
#include <vector>

extern "C" {
#include <compat/config.h>
#include <readline/history.h>
#include <readline/readline.h>
#include <readline/rlprivate.h>
#include <readline/rldefs.h>
#include <readline/histlib.h>
#include <readline/xmalloc.h>
#include <compat/dirent.h>
#include <readline/posixdir.h>
extern int _rl_default_init_file_optional_set;
}

//------------------------------------------------------------------------------
extern "C" {
extern char*        _rl_comment_begin;
} // extern "C"

extern bool get_command_bindings(const char* command, bool friendly, str_base& desc, str_base& category, std::vector<str_moveable>& keys);

extern setting_color g_color_interact;
extern int32 g_prompt_refilter;
extern int32 g_prompt_redisplay;

// TODO: Refactor to avoid globals.
line_buffer*        g_rl_buffer = nullptr;

static str<>        s_last_prompt;
static str_moveable s_needle;

static bool s_build_suggestion_hint = false;
static bool s_suggestion_hint_flush_right = true;
static uint16 s_suggestion_hint_width = 0;
static str_moveable s_suggestion_hint_text;
static suggestion_manager s_suggestion;

static tib::binding_handle s_main_bindings_handle;
static std::shared_ptr<tib::key_table_list> s_main_bindings;
static std::shared_ptr<tib::key_table> s_emacs_standard_bindings;
static std::shared_ptr<tib::key_table> s_vi_insertion_bindings;
static std::shared_ptr<tib::key_table> s_vi_movement_bindings;
static binding_table s_current_table = emacs_table;
static bool s_current_replace = false;

struct owned_color_overrides
{
    // Normalized SGR parameters.
    str_moveable    sparse_bg;
    str_moveable    prompt_prefix_bg;
    str_moveable    prompt_bg;
    str_moveable    rprompt_bg;
    str_moveable    input_bg;
};

static owned_color_overrides s_color_overrides[2]; // {normal, transient}
static str_moveable s_current_prompt_bg; // The prompt_bg that was applied to the current prompt.

//------------------------------------------------------------------------------
static std::shared_ptr<tib::key_table> get_mouse_bindings();

//------------------------------------------------------------------------------
setting_bool g_classify_words(
    "clink.colorize_input",
    "Colorize the input text",
    "When enabled, this colors the words in the input line based on the argmatcher\n"
    "Lua scripts.",
    true);

// This is here because exposing it from host_cmd.cpp caused linkage errors
// for the tests.
setting_bool g_ctrld_exits(
    "cmd.ctrld_exits",
    "Pressing Ctrl-D exits session",
    "Ctrl-D exits cmd.exe when used on an empty line.",
    true);

static setting_color g_color_arg(
    "color.arg",
    "Argument color",
    "The color for arguments in the input line.",
    "bold");

static setting_color g_color_arginfo(
    "color.arginfo",
    "Argument info color",
    "Some argmatchers may show that some flags or arguments accept additional\n"
    "arguments, when listing possible completions.  This color is used for those\n"
    "additional arguments.  (E.g. the \"dir\" in a \"-x dir\" listed completion.)",
    "yellow");

static setting_color g_color_argmatcher(
    "color.argmatcher",
    "Argmatcher color",
    "The color for a command name that has an argmatcher.  If a command name has\n"
    "an argmatcher available, then this color will be used for the command name,\n"
    "otherwise the doskey, cmd, or input color will be used.",
    "");

static setting_color g_color_cmd(
    "color.cmd",
    "Shell command completions",
    "Used when Clink displays shell (CMD.EXE) command completions.",
    "bold");

static setting_color g_color_cmdredir(
    "color.cmdredir",
    "Color for < and > redirection symbols",
    "bold");

static setting_color g_color_cmdsep(
    "color.cmdsep",
    "Color for & and | command separators",
    "bold");

setting_color g_color_description(
    "color.description",
    "Description completion color",
    "The default color for descriptions of completions.",
    "bright cyan");

static setting_color g_color_doskey(
    "color.doskey",
    "Doskey completions",
    "Used when Clink displays doskey macro completions.",
    "bold cyan");

setting_color g_color_executable(
    "color.executable",
    "Color for executable command word",
    "When set, this is the color in the input line for a command word that is\n"
    "recognized as an executable file.",
    "");

static setting_color g_color_filtered(
    "color.filtered",
    "Filtered completion color",
    "The default color for filtered completions.",
    "bold");

static setting_color g_color_flag(
    "color.flag",
    "Flag color",
    "The color for flags in the input line.",
    "default");

static setting_color g_color_hidden(
    "color.hidden",
    "Hidden file completions",
    "Used when Clink displays file completions with the hidden attribute.",
    "");

setting_color g_color_histexpand(
    "color.histexpand",
    "History expansion color",
    "The color for history expansions in the input line.  When this is not set,\n"
    "history expansions are not colored.",
    "");

static setting_color g_color_horizscroll(
    "color.horizscroll",
    "Horizontal scroll marker color",
    "Used when Clink displays < or > to indicate the input line can scroll\n"
    "horizontally when horizontal-scroll-mode is set.",
    "");

static setting_color g_color_input(
    "color.input",
    "Input text color",
    "Used when Clink displays the input line text.",
    "");

static setting_color g_color_message(
    "color.message",
    "Message area color",
    "The color for the Readline message area (e.g. search prompt, etc).",
    "default");

static setting_color g_color_modmark(
    "color.modmark",
    "Modified history line mark color",
    "Used when Clink displays the * mark on modified history lines when\n"
    "mark-modified-lines is set.",
    "");

static setting_color g_color_prompt(
    "color.prompt",
    "Prompt color",
    "When set, this is used as the default color for the prompt.  But it's\n"
    "overridden by any colors set by prompt filter scripts.",
    "");

static setting_color g_color_readonly(
    "color.readonly",
    "Readonly file completions",
    "Used when Clink displays file completions with the readonly attribute.",
    "");

static setting_color g_color_selected(
    "color.selected_completion",
    "Selected completion color",
    "The color for the selected completion with the clink-select-complete command.",
    "");

static setting_color g_color_selection(
    "color.selection",
    "Selection color",
    "The color for selected text in the input line.",
    "");

setting_color g_color_suggestion(
    "color.suggestion",
    "Color for suggestion text",
    "The color for suggestion text to be inserted at the end of the input line.",
    "");

static setting_color g_color_unexpected(
    "color.unexpected",
    "Unexpected argument color",
    "The color for unexpected arguments in the input line.  An argument is\n"
    "unexpected if an argument matcher expected there to be no more arguments\n"
    "in the input line or if the word doesn't match any expected values.",
    "default");

setting_color g_color_unrecognized(
    "color.unrecognized",
    "Color for unrecognized command word",
    "When set, this is the color in the input line for a command word that is not\n"
    "recognized as a command, doskey macro, directory, argmatcher, or executable\n"
    "file.",
    "");

setting_bool g_match_expand_abbrev(
    "match.expand_abbrev",
    "Expand abbreviated paths when completing",
    "Expands unambiguously abbreviated directories in a path when performing\n"
    "completion.",
    true);

setting_bool g_match_expand_envvars(
    "match.expand_envvars",
    "Expand envvars when completing",
    "Expands environment variables in a word before performing completion.",
    false);

setting_bool g_match_wild(
    "match.wild",
    "Match ? and * wildcards when completing",
    "Matches ? and * wildcards and leading . characters when using any of the\n"
    "completion commands.  Turn this off to behave how bash does, and not match\n"
    "wildcards or leading dots.",
    true);

setting_bool g_prompt_async(
    "prompt.async",
    "Enables asynchronous prompt refresh",
    true);

setting_enum g_default_bindings(
    "clink.default_bindings",
    "Selects default key bindings",
    "Clink uses bash key bindings when this is set to 'bash' (the default).\n"
    "When this is set to 'windows' Clink overrides some of the bash defaults with\n"
    "familiar Windows key bindings for Tab, Ctrl+F, Ctrl+M, and some others.",
    "bash,windows",
    0);

extern setting_bool g_debug_log_terminal;
extern setting_bool g_terminal_raw_esc;

extern setting_bool g_autosuggest_enable;
extern setting_bool g_autosuggest_inline;
extern setting_bool g_autosuggest_hint;

extern bool g_debug_log_input_pipeline;



//------------------------------------------------------------------------------
std::shared_ptr<const tib::key_table> get_emacs_standard_bindings()
{
    return s_emacs_standard_bindings;
}



//------------------------------------------------------------------------------
ignore_volatile_matches::ignore_volatile_matches(matches_impl& matches)
: m_matches(matches)
, m_volatile(matches.m_volatile)
{
    if (!s_suggestion.can_update_matches() &&
        matches.is_from_current_input_line())
    {
        m_matches.m_volatile = false;
    }
}

//------------------------------------------------------------------------------
ignore_volatile_matches::~ignore_volatile_matches()
{
    m_matches.m_volatile |= m_volatile;
}



//------------------------------------------------------------------------------
static const char* build_color_sequence(const setting_color& setting, str_base& out, bool include_csi = false)
{
    str<> tmp;
    setting.get(tmp);
    if (tmp.empty())
        return nullptr;

    // WARNING:  Can't use format() because it DOESN'T GROW!

    out.clear();

    if (include_csi)
        out << "\x1b[";

    const char* t = tmp.c_str();
    if (t[0] != '0' || t[1] != ';')
        out << "0;";
    out << tmp;

    if (include_csi)
        out << "m";

    return out.c_str();
}

//------------------------------------------------------------------------------
class rl_more_key_tester : public key_tester
{
public:
    virtual bool    is_bound(const char* seq, int32 len) override
                    {
                        if (len <= 1)
                            return true;
                        // Unreachable; gets handled by translate.
                        assert(!is_bindable_esc(seq, len));
                        tib::ding();
                        return false;
                    }
    virtual bool    translate(const char* seq, int32 len, str_base& out) override
                    {
                        if (is_bindable_esc(seq, len))
                        {
                            out = "\x1b";
                            return true;
                        }
                        return false;
                    }
};

//------------------------------------------------------------------------------
// BUGBUG: AI found this and reused it, but it needs cleanup and a name change,
// and possibly a rewrite.
extern "C" int32 read_key_hook(void)
{
    assert(term_active());
    if (!term_active())
        return 0;

    rl_more_key_tester tester;
    key_tester* old = term_set_key_tester(&tester);

    int32 key = g_key_dispatcher.read_input(true/*wait*/);

    term_set_key_tester(old);
    return terminal_in::is_input_byte(key) ? key : 0;
}

//------------------------------------------------------------------------------
// BUGBUG: AI found this and reused it, but it needs cleanup and a name change,
// and possibly a rewrite.
int32 read_key_direct(bool wait)
{
    if (!term_active())
    {
        assert(false);
        return -1;
    }

    // Allow all key input, but no mouse input.
    key_tester* old = term_set_key_tester(nullptr);

    int32 key = g_key_dispatcher.read_input(wait);

    term_set_key_tester(old);
    return key;
}

//------------------------------------------------------------------------------
static bool find_abort_keyseq(str_base& out)
{
    auto resolved = g_tib->lookup_command(tib::root_bindings, "abort");
    if (!resolved.is_func_name("abort"))
        return false;

    out.concat_no_truncate(resolved.sequence.c_str(), uint32(resolved.sequence.length()));
    return true;
}



//------------------------------------------------------------------------------
static bool s_in_command_output = false;
extern "C" void terminal_begin_command()
{
    // Windows Terminal built-in shell integration (WT v1.18).
    // https://gitlab.freedesktop.org/Per_Bothner/specifications/blob/master/proposals/semantic-prompts.md

    // Only print begin code once per block of command output.
    if (s_in_command_output)
        return;

    // Emit the shell integration code (which is a nop if disabled).
    str<> s;
    if (make_ftsc("133;C", s))
    {
        clink_write(s.c_str(), s.length());
        s_in_command_output = true;
    }
}

//------------------------------------------------------------------------------
extern "C" void terminal_end_command()
{
    // Only print end code one per block of command output.
    if (!s_in_command_output)
        return;

    // Clear the shell integration mode.
    s_in_command_output = false;

    // Emit the shell integration code.
    str<> s;
    if (make_ftsc("133;D", s))
        clink_write(s.c_str(), s.length());
}

//------------------------------------------------------------------------------
void terminal_log_read_key(int c, const char* _src)
{
    str<16> src;
    if (_src)
        src << "  (" << _src << ")";

    if (c >= 0 && c < 0x80)
        LOG("INPUT 0x%02x \"%c\"%s", c, c, src.c_str());
    else
        LOG("INPUT 0x%02x%s", c, src.c_str());
}



//------------------------------------------------------------------------------
static const word_classifications* s_classifications = nullptr;
static const char* s_input_color = nullptr;
static const char* s_selection_color = nullptr;
static const char* s_argmatcher_color = nullptr;
static const char* s_executable_color = nullptr;
static const char* s_command_color = nullptr;
static const char* s_alias_color = nullptr;
static const char* s_arg_color = nullptr;
static const char* s_flag_color = nullptr;
static const char* s_unrecognized_color = nullptr;
static const char* s_none_color = nullptr;
static const char* s_suggestion_color = nullptr;
static const char* s_histexpand_color = nullptr;
int32 g_suggestion_offset = -1;

//------------------------------------------------------------------------------
void rl_module::provide_faces(const tib::input_buffer& buffer, tib::cstring& faces)
{
    if (g_tib->is_read_parameter())
    {
        for (uint32 i = 0; i < faces.length(); ++i)
            faces.set_at(i, tib::FACE_EMPTY);
    }
    else if (s_classifications)
    {
        for (uint32 i = 0; i < faces.length(); ++i)
        {
            char face = s_classifications->get_face(i);
            if (face != FACE_SPACE)
                faces.set_at(i, face);
        }
    }

    if (g_tib->has_selection())
    {
        const tib::textpos_t sel_end = g_tib->get_sel_end();
        for (tib::textpos_t i = g_tib->get_sel_begin(); i < sel_end; ++i)
            faces.set_at(i, tib::FACE_SELECTION);
    }

    uint32 offset;
    uint32 len;
    if (get_select_complete_range(offset, len))
    {
        assert(offset + len <= faces.length());
        if (offset >= faces.length())
            len = 0;
        else if (offset + len > faces.length())
            len = faces.length() - offset;

        while (len--)
            faces.set_at(offset++, tib::FACE_SELECTION);
    }
}

//------------------------------------------------------------------------------
inline const char* fallback_color(const char* preferred, const char* fallback)
{
    return preferred ? preferred : fallback;
}

//------------------------------------------------------------------------------
static const char* get_original_face_def(char face)
{
    static const char c_normal[] = "\x1b[m";

    switch (face)
    {
    default:
        if (s_classifications)
        {
            const char* color = s_classifications->get_face_output(face);
            if (color)
            {
                static str<32> s_out;
                s_out.clear();
                s_out << "\x1b[";
                if (color[0] != '0' || color[1] != ';')
                    s_out << "0;";
                s_out << color << "m";
                return s_out.c_str();
            }
        }
        return nullptr;

    case FACE_MODMARK:          return fallback_color(s_modmark_color, c_normal);
    case FACE_MESSAGE:          return fallback_color(s_message_color, c_normal);

#if 0
    case tib::FACE_INPUT:       return fallback_color(s_input_color, c_normal);
    case tib::FACE_MARK:        return fallback_color(_rl_active_region_start_color, "\x1b[0;7m");
    case tib::FACE_SCROLLER:    return fallback_color(s_horizscroll_color, c_normal);
    case tib::FACE_SELECTION:   return fallback_color(s_selection_color, "\x1b[0;7m");
    case tib::FACE_SUGGESTION:
        assert(g_autosuggest_enable.get());
        assert(s_suggestion_color);
        return s_suggestion_color;
#endif

    case FACE_HISTEXPAND1:
    case FACE_HISTEXPAND2:
        return fallback_color(s_histexpand_color, "\x1b[0;97;45m");


    case FACE_OTHER:        return fallback_color(s_input_color, c_normal);
    case FACE_UNRECOGNIZED: return fallback_color(s_unrecognized_color, fallback_color(s_input_color, c_normal));
    case FACE_EXECUTABLE:   return fallback_color(s_executable_color, fallback_color(s_input_color, c_normal));
    case FACE_COMMAND:      return fallback_color(s_command_color, c_normal);
    case FACE_ALIAS:        return fallback_color(s_alias_color, c_normal);
    case FACE_ARGMATCHER:   return fallback_color(s_argmatcher_color, c_normal);
    case FACE_ARGUMENT:     return fallback_color(s_arg_color, fallback_color(s_input_color, c_normal));
    case FACE_FLAG:         return fallback_color(s_flag_color, c_normal);
    case FACE_NONE:         return fallback_color(s_none_color, c_normal);
    }
}

//------------------------------------------------------------------------------
const char* rl_module::get_face_def(char face)
{
    // This includes custom colors applied by word classifiers.
    static str<64> s_out;
    return apply_override_input_background(get_original_face_def(face), s_out);
}

//------------------------------------------------------------------------------
const char* rl_module::get_face_hyperlink(char face)
{
    static const char c_doc_histexpand[] = "https://chrisant996.github.io/clink/clink.html#using-history-expansion";

    switch (face)
    {
    case FACE_HISTEXPAND1:
    case FACE_HISTEXPAND2:
        return c_doc_histexpand;
    }

    return nullptr;
}



//------------------------------------------------------------------------------
void set_suggestion_started(const char* line)
{
    s_suggestion.set_started(line);
}

//------------------------------------------------------------------------------
void set_suggestions(const char* line, uint32 endword_offset, suggestions* suggestions)
{
    s_suggestion.set(line, endword_offset, suggestions);
}

//------------------------------------------------------------------------------
bool get_suggestions(suggestions& out)
{
    return s_suggestion.get(out);
}

//------------------------------------------------------------------------------
bool can_suggest_internal(const line_state& line)
{
    return s_suggestion.can_suggest(line);
}

//------------------------------------------------------------------------------
void suppress_suggestions()
{
    s_suggestion.suppress_suggestions();
}

//------------------------------------------------------------------------------
bool has_suggestion()
{
    return s_suggestion.has_suggestion();
}

//------------------------------------------------------------------------------
bool get_visible_suggestion(str_base& suffix, const char** usage, uint16* width)
{
    return s_suggestion.get_visible(suffix, usage, width);
}

//------------------------------------------------------------------------------
bool insert_suggestion(suggestion_action action)
{
    return s_suggestion.insert(action);
}

//------------------------------------------------------------------------------
bool pause_suggestions(bool pause)
{
    return s_suggestion.pause(pause);
}

//------------------------------------------------------------------------------
bool is_locked_against_suggestions()
{
    return s_suggestion.is_locked_against_suggestions();
}

//------------------------------------------------------------------------------
extern "C" void lock_against_suggestions(int lock)
{
    s_suggestion.lock_against_suggestions(!!lock);
}

//------------------------------------------------------------------------------
extern "C" void clear_suggestion()
{
    if (!is_locked_against_suggestions())
        s_suggestion.clear();
}

//------------------------------------------------------------------------------
static void append_face(str_base& s, char face, uint32 count)
{
    while (count--)
        s.concat(&face, 1);
}

//------------------------------------------------------------------------------
const char* get_suggestion_hint_text(uint16* width)
{
    if (width)
        *width = s_suggestion_hint_width;
    return s_suggestion_hint_text.c_str();
}

//------------------------------------------------------------------------------
bool can_show_suggestion_hint()
{
    const bool flush_right = (g_tib->get_origin().x - 1 + g_tib->get_extent().x == term_get_columns() &&
                              (!g_tib->get_border() || !g_tib->get_border()->has_right()));
    if (flush_right != s_suggestion_hint_flush_right)
    {
        s_suggestion_hint_flush_right = flush_right;
        s_build_suggestion_hint = true;
    }

    if (s_build_suggestion_hint)
    {
        s_suggestion_hint_text.clear();
        s_suggestion_hint_width = 0;
        if (g_autosuggest_hint.get())
        {
            static const char c_normal[] = "\x1b[m";
            static const char c_hyperlink[] = "\x1b]8;;";
            static const char c_BEL[] = "\a";
            static const char c_doc_autosuggest[] = DOC_HYPERLINK_AUTOSUGGEST;

            int32 type;
            str_moveable tmp;

            auto resolved = g_tib->lookup_keyseq(tib::root_bindings, "\x1b[C", 3);
            const bool has_right = (resolved.outcome == tib::dispatch_outcome::match &&
                                    g_autosuggest_inline.get() &&
                                    (resolved.is_func_name("win-cursor-forward") ||
                                     resolved.is_func_name("forward-char") ||
                                     resolved.is_func_name("forward-byte") ||
                                     resolved.is_func_name("end-of-line")));
            auto func_f2 = g_tib->lookup_keyseq(tib::root_bindings, "\x1bOQ", 3);
            const char* toggle_key_name = nullptr;
            if (func_f2.is_func_name("clink-toggle-suggestion-list"))
            {
                toggle_key_name = "F2";
            }
            else
            {
                str<> desc;
                str<> cat;
                std::vector<str_moveable> keys;
                if (get_command_bindings("clink-toggle-suggestion-list", true/*friendly*/, desc, cat, keys) && keys.size())
                {
                    tmp = std::move(keys[0]);
                    toggle_key_name = tmp.c_str();
                }
            }
            if (has_right || toggle_key_name)
            {
                s_suggestion_hint_text.concat("    ");
            }
            if (has_right)
            {
                s_suggestion_hint_text << s_suggestion_color << "\x1b[7m" << "Right" << "\x1b[27m=";
                s_suggestion_hint_text << c_hyperlink << c_doc_autosuggest << c_BEL;
                if (toggle_key_name)
                    s_suggestion_hint_text << "Insert";
                else
                    s_suggestion_hint_text << "Insert Suggestion";
                s_suggestion_hint_text << c_hyperlink << c_BEL;
                if (toggle_key_name)
                    s_suggestion_hint_text << " ";
            }
            if (toggle_key_name)
            {
                s_suggestion_hint_text << s_suggestion_color << "\x1b[7m" << toggle_key_name << "\x1b[27m=";
                s_suggestion_hint_text << c_hyperlink << c_doc_autosuggest << c_BEL;
                s_suggestion_hint_text << "List";
                if (!has_right)
                    s_suggestion_hint_text << " Suggestions";
                s_suggestion_hint_text << c_hyperlink << c_BEL;
            }
            s_suggestion_hint_width = cell_count(s_suggestion_hint_text.c_str());
            // Pad it with a trailing space to avoid wrap issues, but only if
            // the input line is flush with the right edge of the terminal.
            if (s_suggestion_hint_width && s_suggestion_hint_flush_right)
                ++s_suggestion_hint_width;
        }
        s_build_suggestion_hint = false;
    }
    return !s_suggestion_hint_text.empty();
}



//------------------------------------------------------------------------------
static const matches* s_matches = nullptr;

//------------------------------------------------------------------------------
extern "C" void free_match_list_hook(char** matches)
{
    destroy_matches_lookaside(matches);
}

//------------------------------------------------------------------------------
static void adjust_completion_defaults()
{
    if (!s_matches || !g_rl_buffer)
        return;

    if (g_match_expand_envvars.get())
    {
        const int32 word_break = s_matches->get_word_break_position();
        const int32 word_len = g_rl_buffer->get_cursor() - word_break;
        const char* buffer = g_rl_buffer->get_buffer();

#ifdef DEBUG
        const int32 dbg_row = dbg_get_env_int("DEBUG_EXPANDENVVARS");
        if (dbg_row > 0)
        {
            str<> tmp;
            tmp.format("\x1b[s\x1b[%dHexpand envvars in:  ", dbg_row);
            tib::term_out(tmp.c_str(), tmp.length());
            tmp.format("\x1b[0;37;7m%.*s\x1b[m", word_len, buffer + word_break);
            tib::term_out(tmp.c_str(), tmp.length());
            tib::term_out("\x1b[K\x1b[u");
        }
#endif

        str<> out;
        if (os::expand_env(buffer + word_break, word_len, out))
        {
            const bool quoted = (rl_filename_quote_characters &&
                                rl_completer_quote_characters &&
                                *rl_completer_quote_characters &&
                                word_break > 0 &&
                                buffer[word_break - 1] == *rl_completer_quote_characters);
            const bool need_quote = !quoted && _rl_strpbrk(out.c_str(), rl_filename_quote_characters);
            const char qc = need_quote ? *rl_completer_quote_characters : '\0';
            const char qs[2] = { qc };
            bool close_quote = qc && buffer[word_break + word_len] != qc;

            g_rl_buffer->begin_undo_group();
            g_rl_buffer->set_cursor(word_break);
            g_rl_buffer->remove(word_break, word_break + word_len);
            if (qc)
                g_rl_buffer->insert(qs);
            g_rl_buffer->insert(out.c_str());
            if (close_quote)
                g_rl_buffer->insert(qs);
            g_rl_buffer->end_undo_group();

            force_update_internal(false); // Update needle since line changed.
            reset_generate_matches();
            return;
        }
    }

    if (rl_completion_type == '%' && g_default_bindings.get() == 1)
    {
        // Give a chance to apply a match selection filter that accepts '.'
        // prefix like Windows normally does.
        reselect_matches();
    }
}

//------------------------------------------------------------------------------
const char* get_last_prompt()
{
    return s_last_prompt.c_str();
}

//------------------------------------------------------------------------------
static bool s_left_text_modmark = false;

//------------------------------------------------------------------------------
// Sets the left text to the modmark (if any), followed by the editing mode
// string (if any), followed by the last line of the prompt.
//
// A message replaces the left text, so the modmark is hidden while a message
// is shown.  A read-parameter prompt is appended after the left text, so the
// modmark remains visible while reading a parameter.
void refresh_prompt_mode_string()
{
    if (!g_tib)
        return;

    static str_moveable s_left;
    s_left.clear();

    s_left_text_modmark = has_modmark();
    if (s_left_text_modmark)
    {
        if (s_modmark_color)
            s_left.concat(s_modmark_color);
        s_left.concat("*", 1);
        if (s_modmark_color)
            s_left.concat("\x1b[m", 3);
    }

    // Only add mode strings in the normal (not transient) prompt.
    const bool transient = transient_prompt_context::is_transient();
    if (!transient)
    {
        // Strip the RL_PROMPT_START_IGNORE and RL_PROMPT_END_IGNORE markers.
        if (const char* mode = get_editing_mode_string())
        {
            for (; *mode; ++mode)
            {
                if (*mode != RL_PROMPT_START_IGNORE && *mode != RL_PROMPT_END_IGNORE)
                    s_left.concat(mode, 1);
            }
        }
    }

    // The override was already applied to g_prompt by set_prompt().
    if (!s_left.empty() && !s_current_prompt_bg.empty())
    {
        str<> tmp;
        override_text_background(s_left.c_str(), s_current_prompt_bg.c_str(), tmp);
        s_left = tmp.c_str();
    }

    s_left.concat(g_prompt.c_str(), g_prompt.length());
    g_tib->set_left_text(s_left.c_str());
}

//------------------------------------------------------------------------------
static void refresh_right_text()
{
    const bool transient = transient_prompt_context::is_transient();
    const str_base& bg = s_color_overrides[transient].rprompt_bg;
    if (g_rprompt.empty() || bg.empty())
    {
        g_tib->set_right_text(g_rprompt.c_str());
        return;
    }

    str<> tmp;
    override_text_background(g_rprompt.c_str(), bg.c_str(), tmp);
    g_tib->set_right_text(tmp.c_str());
}

//------------------------------------------------------------------------------
// Refreshes the left text if the modmark state differs from the state the
// left text was last built with.
void refresh_prompt_modmark()
{
    if (has_modmark() != s_left_text_modmark)
        refresh_prompt_mode_string();
}

//------------------------------------------------------------------------------
void init_prompt(const str_base& prompt, const str_base& rprompt)
{
    const char* last_line = strrchr(prompt.c_str(), '\n');
    last_line = last_line ? last_line + 1 : prompt.c_str();
    g_prompt_prefix.clear();
    g_prompt.clear();
    g_rprompt.clear();
    g_prompt_prefix.concat(prompt.c_str(), int32(last_line - prompt.c_str()));
    g_prompt = last_line;
    g_rprompt.concat(rprompt.c_str(), rprompt.length());
    refresh_prompt_mode_string();
    refresh_right_text();
}

//------------------------------------------------------------------------------
static bool s_tib_colors_overridden = false; // Whether the current tib color table has an override applied.
static void apply_tib_color_table()
{
    static const char c_normal[] = "\x1b[m";
    std::shared_ptr<tib::color_table> colors = std::make_shared<tib::color_table>();

    const bool transient = transient_prompt_context::is_transient();
    s_tib_colors_overridden = !s_color_overrides[transient].input_bg.empty();

    str<64> tmp;
    auto set_color = [&](tib::color_element element, const char* color)
    {
        colors->set_color(element, apply_override_input_background(color, tmp));
    };

    // The border definition owns the border's colors, so the background color
    // override doesn't apply to the border.
    colors->set_color(tib::color_element::border, c_normal);

    set_color(tib::color_element::base, c_normal);
    set_color(tib::color_element::message, fallback_color(s_message_color, c_normal));
    set_color(tib::color_element::input, fallback_color(s_input_color, c_normal));
    set_color(tib::color_element::input_selection, fallback_color(s_selection_color, "\x1b[0;7m"));
    set_color(tib::color_element::input_mark, fallback_color(_rl_active_region_start_color, "\x1b[0;7m"));
    set_color(tib::color_element::input_scroller, fallback_color(s_horizscroll_color, c_normal));
    set_color(tib::color_element::suggestion, s_suggestion_color);
    g_tib->set_color_table(colors);
}

//------------------------------------------------------------------------------
// Applies the tib color table only if there's an override background color for
// the current prompt context, or if the current color table was built with one.
void maybe_apply_tib_color_table()
{
    const bool transient = transient_prompt_context::is_transient();
    if (s_tib_colors_overridden || !s_color_overrides[transient].input_bg.empty())
        apply_tib_color_table();
}

//------------------------------------------------------------------------------
const char* apply_override_input_background(const char* sgr, str_base& out)
{
    if (!sgr)
        return sgr;
    const bool transient = transient_prompt_context::is_transient();
    if (s_color_overrides[transient].input_bg.empty())
        return sgr;
    override_sgr_background(sgr, s_color_overrides[transient].input_bg.c_str(), out);
    return out.c_str();
}

//------------------------------------------------------------------------------
const char* apply_override_input_background_to_text(const char* text, str_base& out)
{
    if (!text || !*text)
        return text;
    const bool transient = transient_prompt_context::is_transient();
    if (s_color_overrides[transient].input_bg.empty())
        return text;
    override_text_background(text, s_color_overrides[transient].input_bg.c_str(), out);
    return out.c_str();
}

//------------------------------------------------------------------------------
// Applies the left side prompt overrides to the prompt string.
static void apply_prompt_overrides(str_base& prompt, bool transient)
{
    const owned_color_overrides& overrides = s_color_overrides[transient];
    if (overrides.sparse_bg.empty() && overrides.prompt_prefix_bg.empty() && overrides.prompt_bg.empty())
        return;

    static const char c_normal[] = "\x1b[m";
    const char* text = prompt.c_str();
    const char* last_line = strrchr(text, '\n');
    last_line = last_line ? last_line + 1 : text;

    str<> out;
    str<> tmp;

    // When prompt.spacing is sparse, the host inserts a newline at the
    // beginning of the prompt (but not in the transient prompt).
    if (!transient && *text == '\n' && is_sparse_prompt_spacing())
    {
        if (overrides.sparse_bg.empty())
            out << "\n";
        else
            out << "\x1b[0;" << overrides.sparse_bg.c_str() << "m\n" << c_normal;
        ++text;
    }

    if (text < last_line)
    {
        str<> prefix;
        prefix.concat(text, int32(last_line - text));
        if (overrides.prompt_prefix_bg.empty())
        {
            out << prefix.c_str();
        }
        else
        {
            override_text_background(prefix.c_str(), overrides.prompt_prefix_bg.c_str(), tmp);
            out << tmp.c_str() << c_normal;
        }
    }

    if (overrides.prompt_bg.empty())
    {
        out << last_line;
    }
    else
    {
        override_text_background(last_line, overrides.prompt_bg.c_str(), tmp);
        out << tmp.c_str();
    }

    prompt = out.c_str();
}

//------------------------------------------------------------------------------
static bool set_override(str_moveable& member, const char* sgr)
{
    str<> bg;
    normalize_sgr_background(sgr, bg);
    if (member.equals(bg.c_str()))
        return false;

    dbg_ignore_scope(snapshot, "s_color_overrides");
    member = bg.c_str();
    return true;
}

//------------------------------------------------------------------------------
void clink_set_color_overrides(const color_overrides* _overrides, bool transient)
{
    const color_overrides none;
    const color_overrides& overrides = _overrides ? *_overrides : none;
    owned_color_overrides& owned = s_color_overrides[transient];

    // These take effect the next time set_prompt() is called.
    set_override(owned.sparse_bg, overrides.sparse_bg);
    set_override(owned.prompt_prefix_bg, overrides.prompt_prefix_bg);
    set_override(owned.prompt_bg, overrides.prompt_bg);

    const bool rprompt_changed = set_override(owned.rprompt_bg, overrides.rprompt_bg);
    const bool input_changed = set_override(owned.input_bg, overrides.input_bg);

    // If editing is in progress, update the colors that were already given to
    // tib.  Otherwise on_begin_line() takes care of it.
    if ((rprompt_changed || input_changed) && g_tib && g_rl_buffer)
    {
        apply_tib_color_table();
        refresh_right_text();
        want_redisplay_readline();
    }
}

//------------------------------------------------------------------------------
bool clink_get_color_overrides(color_overrides& out, bool transient)
{
    const owned_color_overrides& owned = s_color_overrides[transient];
    bool any = false;
    auto get = [&any](const str_base& member) -> const char*
    {
        if (member.empty())
            return nullptr;
        any = true;
        return member.c_str();
    };

    out.sparse_bg = get(owned.sparse_bg);
    out.prompt_prefix_bg = get(owned.prompt_prefix_bg);
    out.prompt_bg = get(owned.prompt_bg);
    out.rprompt_bg = get(owned.rprompt_bg);
    out.input_bg = get(owned.input_bg);
    return any;
}

//------------------------------------------------------------------------------
static char* completion_word_break_hook()
{
    // When processing pending input or macro input, adjust_completion_word()
    // can get called before gen_completion_matches() and end up using stale
    // word break info.  E.g. macro input "echo %user\t".
    maybe_collect_words();
    return nullptr;
}

//------------------------------------------------------------------------------
static char adjust_completion_word(char quote_char, int32 *found_quote, int32 *delimiter)
{
    // This is too late to call maybe_collect_words(); by the time this is
    // called, rl_find_completion_word() has already modified the caret.
    if (s_matches)
    {
        // Override Readline's word break position.  Often it's the same as
        // what Clink chose (possibly with help from generators), but Clink must
        // override it otherwise things go wrong in edge cases such as issue #59
        // (https://github.com/chrisant996/clink/issues/59).
        assert(s_matches->get_word_break_position() >= 0);
        if (s_matches->get_word_break_position() >= 0)
        {
            const auto old_caret = g_tib->get_caret();
            g_tib->set_caret(min<tib::textpos_t>(s_matches->get_word_break_position(), g_tib->get_length()));
            rl_sync_with_clink::sync();

            const char* pqc = nullptr;
            if (g_tib->get_caret() > 0)
            {
                // Check if the preceding character is a quote.
                pqc = strchr(rl_completer_quote_characters, g_tib->get_text().c_str()[g_tib->get_caret() - 1]);
                if (g_tib->get_caret() < old_caret && !(pqc && *pqc))
                {
                    // If the preceding character is not a quote, but the
                    // caret got moved and it points at a quote, then advance
                    // the caret so that lua scripts don't have to do quote
                    // handling.
                    pqc = strchr(rl_completer_quote_characters, g_tib->get_text().c_str()[g_tib->get_caret()]);
                    if (pqc && *pqc)
                        g_tib->set_caret(g_tib->get_caret() + 1);
                }
            }
            if (pqc && *pqc)
            {
                quote_char = *pqc;
                switch (quote_char)
                {
                case '\'':  *found_quote = RL_QF_SINGLE_QUOTE; break;
                case '\"':  *found_quote = RL_QF_DOUBLE_QUOTE; break;
                default:    *found_quote = RL_QF_OTHER_QUOTE; break;
                }
            }
            else
            {
                quote_char = 0;
                *found_quote = 0;
            }

            *delimiter = 0;
        }
    }

    return quote_char;
}

//------------------------------------------------------------------------------
extern "C" int32 is_exec_ext(const char* ext)
{
    return path::is_executable_extension(ext);
}

//------------------------------------------------------------------------------
static bool ensure_matches_size(char**& matches, int32 count, int32& reserved)
{
    count += 2;
    if (count > reserved)
    {
        int32 new_reserve = 64;
        while (new_reserve < count)
        {
            int32 prev = new_reserve;
            new_reserve <<= 1;
            if (new_reserve < prev)
                return false;
        }
        char **new_matches = (char **)realloc(matches, new_reserve * sizeof(matches[0]));
        if (!new_matches)
            return false;

        matches = new_matches;
        reserved = new_reserve;
    }
    return true;
}

//------------------------------------------------------------------------------
static bool is_complete_with_wild()
{
    return g_match_wild.get() || is_globbing_wild();
}

//------------------------------------------------------------------------------
static char** alternative_matches(const char* text, int32 start, int32 end)
{
    rl_attempted_completion_over = 1;

    if (!s_matches)
        return nullptr;

    // If this assertion fails, the word break info may be out of sync, so a
    // fix would need to located further upstream.
    assert(!need_collect_words());

    const display_filter_flags flags = display_filter_flags::none;
    if (matches* regen = maybe_regenerate_matches(text, flags))
    {
        // It's ok to redirect s_matches here because s_matches is reset in
        // every rl_module::dispatch_key() call.
        s_matches = regen;
    }
    else
    {
        update_matches();
    }

    // Special case for possible-completions with a tilde by itself:  return no
    // matches so that it doesn't list anything.  Bash lists user accounts, but
    // Clink only supports tilde for the current user account.
    if (rl_completion_type == '?' && strcmp(text, "~") == 0)
        return nullptr;

    // Strip quotes so `"foo\"ba` can complete to `"foo\bar"`.  Stripping
    // quotes may seem surprising, but it's what CMD does and it works well.
    str_moveable tmp;
    concat_strip_quotes(tmp, text);

    // Handle tilde expansion.
    bool just_tilde = false;
    if (rl_complete_with_tilde_expansion && tmp.c_str()[0] == '~')
    {
        just_tilde = !tmp.c_str()[1];
        if (!path::tilde_expand(tmp))
            just_tilde = false;
        else if (just_tilde)
            path::maybe_strip_last_separator(tmp);
    }

    // Expand an abbreviated path.
    bool override = false;
    override_match_line_state omls;
    if (g_match_expand_abbrev.get() && !s_matches->get_match_count())
    {
        const char* in = tmp.c_str();
        str_moveable expanded;
        const bool disambiguated = os::disambiguate_abbreviated_path(in, expanded);
        if (expanded.length())
        {
#ifdef DEBUG
            if (dbg_get_env_int("DEBUG_EXPANDABBREV"))
                printf("\x1b[s\x1b[H\x1b[97;48;5;22mEXPANDED:  \"%s\" + \"%s\" (%s)\x1b[m\x1b[K\x1b[u", expanded.c_str(), in, disambiguated ? "UNIQUE" : "ambiguous");
#endif
            if (disambiguated)
            {
                expanded.concat(in);
                assert(in + strlen(in) == tmp.c_str() + tmp.length());
            }

            do_slash_translation(expanded, strpbrk(tmp.c_str(), "/\\"));

            if (!disambiguated)
            {
stop:
                assert(g_rl_buffer);
                g_rl_buffer->begin_undo_group();
                g_rl_buffer->remove(start, start + in - tmp.c_str());
                g_rl_buffer->set_cursor(start);
                g_rl_buffer->insert(expanded.c_str());
                g_rl_buffer->end_undo_group();
                // Force the menu-complete family of commands to regenerate
                // matches, otherwise they'll have no matches.
                override_last_command(nullptr, nullptr, true/*force_when_null*/);
                return nullptr;
            }
            else
            {
                in = tmp.c_str() + tmp.length();
                if (path::is_separator(expanded[expanded.length() - 1]))
                    goto stop;
                tmp = std::move(expanded);
                // Override the input editor's line state info to generate
                // matches using the expanded path, without actually modifying
                // the Readline line buffer (since we're inside a Readline
                // callback and Readline isn't prepared for the buffer to
                // change out from under it).
                override = true;
            }
        }
    }

    if (s_matches->is_fully_qualify())
    {
        // Note that this can further adjust an expanded abbreviated path
        // using it to override the match line state.
        omls.fully_qualify(start, end, tmp, s_matches->is_command_word());
        override = true;
    }
    else if (override)
    {
        // This applies an expanded abbreviated path.
        omls.override(start, end, tmp.c_str(), s_matches->is_command_word());
    }

    // Perform completion again after overriding match line state.
    if (override)
    {
        update_matches();
        if (matches* regen = maybe_regenerate_matches(tmp.c_str(), flags))
        {
            // It's ok to redirect s_matches here because s_matches is reset in
            // every rl_module::dispatch_key() call.
            s_matches = regen;
        }
    }

    // Handle the match.wild setting.
    const char* pattern = nullptr;
    if (is_complete_with_wild())
    {
        if (!is_literal_wild() && !just_tilde)
            tmp.concat("*");
        pattern = tmp.c_str();
    }

    matches_iter iter = s_matches->get_iter(pattern);
    if (!iter.next())
        return nullptr;

#ifdef DEBUG
    const int32 debug_matches = dbg_get_env_int("DEBUG_MATCHES");
#endif

    // Identify common prefix.
    char* end_prefix = rl_last_path_separator(text);
    if (end_prefix)
        end_prefix++;
    else if (ISALPHA(uint8(text[0])) && text[1] == ':')
        end_prefix = (char*)text + 2;
    int32 len_prefix = end_prefix ? end_prefix - text : 0;

    // The command_word status is about the word index for which matches were
    // generated, not about the individual matches.  Either every match will
    // include the flag or every match will omit the flag.  If any match has
    // the flag, then the matches_lookaside table marks itself accordingly.
    const uint8 base_flags = (s_matches->is_command_word() ? MATCH_FLAG_COMMAND_WORD : 0);

    // Deep copy of the generated matches.  Inefficient, but this is how
    // readline wants them.
    str<32> lcd;
    int32 count = 0;
    int32 reserved = 0;
    char** matches = nullptr;
    if (!ensure_matches_size(matches, s_matches->get_match_count(), reserved))
        return nullptr;
    matches[0] = (char*)malloc((end - start) + 1);
    memcpy(matches[0], text, end - start);
    matches[0][(end - start)] = '\0';
    do
    {
        match_type type = iter.get_match_type();

        ++count;
        if (!ensure_matches_size(matches, count, reserved))
        {
            --count;
            break;
        }

        // PACKED MATCH FORMAT is:
        //  - N bytes:  MATCH (nul terminated char string)
        //  - 1 byte:   TYPE (uint8)
        //  - 1 byte:   APPEND CHAR (char)
        //  - 1 byte:   FLAGS (uint8)
        //  - N bytes:  DISPLAY (nul terminated char string)
        //  - N bytes:  DESCRIPTION (nul terminated char string)
        //
        // WARNING:  Several things rely on this memory layout, including
        // display_match_list_internal, matches_lookaside, and
        // match_display_filter.

        uint8 flags = base_flags;
        // if (s_matches->is_command_word())
        //     flags |= MATCH_FLAG_COMMAND_WORD;
        if (iter.get_match_append_display())
            flags |= MATCH_FLAG_APPEND_DISPLAY;

        shadow_bool suppress_append = iter.get_match_suppress_append();
        if (suppress_append.is_explicit())
        {
            flags |= MATCH_FLAG_HAS_SUPPRESS_APPEND;
            if (suppress_append.get())
                flags |= MATCH_FLAG_SUPPRESS_APPEND;
        }

        const char* const match = iter.get_match();
        const char* const display = iter.get_match_display();
        const char* const description = iter.get_match_description();
        const size_t packed_size = calc_packed_size(match, display, description);
        char* ptr = (char*)malloc(packed_size);

        matches[count] = ptr;

        if (!pack_match(ptr, packed_size, match, type, display, description, iter.get_match_append_char(), flags))
        {
            --count;
            free(ptr);
            continue;
        }

#ifdef DEBUG
        // Set DEBUG_MATCHES=-5 to print the first 5 matches.
        if (debug_matches > 0 || (debug_matches < 0 && count - 1 < 0 - debug_matches))
            printf("%u: %s, %04.4x => %s\n", count - 1, match, type, matches[count]);
#endif
    }
    while (iter.next());
    matches[count + 1] = nullptr;

    create_matches_lookaside(matches);
    update_rl_modes_from_matches(s_matches, iter, count);

    return matches;
}

//------------------------------------------------------------------------------
static bool match_display_filter(const char* needle, char** matches, ::matches& out, display_filter_flags flags)
{
    if (!s_matches)
        return false;

    return s_matches->match_display_filter(needle, matches, &out, flags);
}

//------------------------------------------------------------------------------
static bool match_display_filter_callback(char** matches, ::matches& out)
{
    return match_display_filter(s_needle.c_str(), matches, out, display_filter_flags::none);
}

//------------------------------------------------------------------------------
static int32 compare_lcd(const char* a, const char* b)
{
    return str_compare<char, true/*compute_lcd*/>(a, b);
}

//------------------------------------------------------------------------------
// If the input text starts with a slash and doesn't have any other slashes or
// path separators, then preserve the original slash in the lcd.  Otherwise it
// converts "somecommand /" to "somecommand \" and we lose the ability to try
// completing to test if an argmatcher has defined flags for "somecommand".
static void postprocess_lcd(char* lcd, const char* text)
{
    if (*text != '/')
        return;

    while (*(++text))
        if (*text == '/' || path::is_separator(*text))
            return;

    lcd[0] = '/';
}

//------------------------------------------------------------------------------
void load_user_inputrc(const char* state_dir, bool no_user)
{
#if defined(PLATFORM_WINDOWS)
    extern bool is_test_harness();
    if (is_test_harness())
        return;

    // Remember to update clink_info() if anything changes in here.

    static const char* const env_vars[] = {
        "clink_inputrc",
        "", // Magic value handled specially below.
        "userprofile",
        "localappdata",
        "appdata",
        "home"
    };

    static const char* const file_names[] = {
        ".inputrc",
        "_inputrc",
        "clink_inputrc",
    };

    rollback<int32> rb_load_user_inputrc(_rl_load_user_init_file, !no_user);

    for (const char* env_var : env_vars)
    {
        str<280> path;
        if (!*env_var && state_dir && *state_dir)
            path.copy(state_dir);
        else if (!*env_var || !os::get_env(env_var, path))
            continue;

        int32 base_len = path.length();

        for (int32 j = 0; j < sizeof_array(file_names); ++j)
        {
            path.truncate(base_len);
            path::append(path, file_names[j]);

            if (!rl_read_init_file(path.c_str()))
            {
                LOG("Found Readline inputrc at '%s'", path.c_str());
                return;
            }
        }
    }
#endif // PLATFORM_WINDOWS
}

//------------------------------------------------------------------------------
static std::shared_ptr<tib::key_table> get_key_table(int table)
{
    switch (table)
    {
    case emacs_table:
        return s_emacs_standard_bindings;
    case vi_insertion_table:
        return s_vi_insertion_bindings;
    case vi_movement_table:
        return s_vi_movement_bindings;
    default:
        return nullptr;
    }
}

//------------------------------------------------------------------------------
// Replace mode overlays the vi insertion table, so control keys fall through
// to the vi insertion bindings.
static std::shared_ptr<tib::key_table> get_vi_replace_bindings()
{
    static std::shared_ptr<tib::key_table> s_bindings;
    if (!s_bindings)
    {
        s_bindings = std::make_shared<tib::key_table>();
        s_bindings->add("%s", tib::binding_target_func("vi-overstrike"), true);
        s_bindings->add("\x08", tib::binding_target_func("vi-overstrike-delete"));
        s_bindings->add("\x7f", tib::binding_target_func("vi-overstrike-delete"));
        if (const char* esc = get_bindable_esc())
            s_bindings->add(esc, tib::binding_target_func("vi-movement-mode"));
        else
            s_bindings->add("\x1b", tib::binding_target_func("vi-movement-mode"));
    }
    return s_bindings;
}

//------------------------------------------------------------------------------
static void bind_keyseq_translated(const char* keys, int32 keys_len, const char* target, const std::shared_ptr<tib::key_table>& t)
{
#ifdef TIB_TODO // For now it's accepted that non-existent commands are in the lists.
    assert(tib::editor_context::lookup_registered_command(target));
#endif
    if (!target || !*target)
    {
        tib::cstring seq;
        seq.set(keys, keys_len);
        t->remove(seq);
    }
    else if (!is_luafunc_command(target) &&
             !tib::editor_context::lookup_registered_command(target))
    {
        return;
    }
    else
    {
        t->add(keys, keys_len, tib::binding_target_func(target));
    }
}

//------------------------------------------------------------------------------
static void clink_bind_translated(int is_macro, const char* keys, int keys_len, const char* target, std::shared_ptr<tib::key_table> t)
{
    assert(t);
    if (!t)
        return;

    if (!is_macro || !target)
    {
        bind_keyseq_translated(keys, keys_len, target, t);
    }
    else if (strnicmp(target, "luafunc:", 8) == 0)
    {
        t->add(keys, keys_len, tib::binding_target_func(target));
    }
    else
    {
        t->add(keys, keys_len, tib::binding_target_macro(target));
    }
}

//------------------------------------------------------------------------------
extern "C" void clink_bind_translated(int is_macro, const char* keys, int keys_len, const char* target, int table)
{
    if (!get_key_table(table))
        return;
    clink_bind_translated(is_macro, keys, keys_len, target, get_key_table(table));
}

//------------------------------------------------------------------------------
static void set_key_table(binding_table table, bool replace_mode)
{
    std::shared_ptr<tib::key_table> t = get_key_table(table);
    if (!t)
        return;

    if (!s_main_bindings_handle)
    {
        s_main_bindings = std::make_shared<tib::key_table_list>();
        s_main_bindings->emplace_back(s_emacs_standard_bindings);
        s_main_bindings_handle = g_tib->add_bindings(s_main_bindings);
    }

    // Later tables have priority.
    s_main_bindings->clear();
    s_main_bindings->emplace_back(std::move(t));
    if (replace_mode)
        s_main_bindings->emplace_back(get_vi_replace_bindings());
    s_main_bindings->emplace_back(get_mouse_bindings());
    s_current_table = table;
    s_current_replace = replace_mode;

    if (g_tib)
        g_tib->set_overwrite_mode(g_tib->get_overwrite_mode()); // Refresh cursor style.
}

//------------------------------------------------------------------------------
void set_key_table(binding_table table)
{
    set_key_table(table, false);
}

//------------------------------------------------------------------------------
// Returns the binding_table for a Readline keymap name, or -1 if the name isn't
// supported.
int32 keymap_name_to_table(const char* name)
{
    if (!name)
        return -1;
    if (stricmp(name, "emacs") == 0 || stricmp(name, "emacs-standard") == 0)
        return emacs_table;
    if (stricmp(name, "vi") == 0 || stricmp(name, "vi-move") == 0 || stricmp(name, "vi-command") == 0)
        return vi_movement_table;
    if (stricmp(name, "vi-insert") == 0)
        return vi_insertion_table;
    return -1;
}

//------------------------------------------------------------------------------
// Looks up a key sequence in the specified key table (rather than the current
// one).
tib::resolved_binding lookup_keyseq_in_table(binding_table table, const char* keyseq, size_t len)
{
    if (!g_tib || !get_key_table(table))
        return {};

    if (table == s_current_table && !s_current_replace)
        return g_tib->lookup_keyseq(tib::root_bindings, keyseq, len);

    // Temporarily swap in the requested table.
    const auto saved_table = s_current_table;
    const bool saved_replace = s_current_replace;
    set_key_table(table, false);
    tib::resolved_binding resolved = g_tib->lookup_keyseq(tib::root_bindings, keyseq, len);
    set_key_table(saved_table, saved_replace);
    return resolved;
}

//------------------------------------------------------------------------------
extern "C" int get_key_table(void)
{
    return s_current_table;
}

//------------------------------------------------------------------------------
// Selects the key table for the current editing mode and vi keymap.
void select_editing_key_table(bool force)
{
    if (!g_tib)
        return;

    binding_table table = emacs_table;
    bool replace_mode = false;

    if (is_vi_editing_mode())
    {
        switch (get_vi_keymap())
        {
        case vi_keymap::command:
            table = vi_movement_table;
            break;
        case vi_keymap::replace:
            replace_mode = true;
            __fallthrough;
        default:
            table = vi_insertion_table;
            break;
        }
    }

    if (table != s_current_table || force)
        set_key_table(table, replace_mode);
}

//------------------------------------------------------------------------------
static const char* clink_translate_keyseq(const char* keyseq, int32& keys_len)
{
    assert(keyseq && *keyseq);

    static char* s_keys = nullptr;
    static size_t s_capacity = 0;

    size_t need = 1 + (2 * strlen(keyseq));
    if (need > s_capacity)
    {
        dbg_ignore_scope(snapshot, "clink_translate_keyseq");
        need *= 3;
        need /= 2;
        char* tmp = (char*)malloc(need);
        if (!tmp)
            return nullptr;
        s_keys = tmp;
        s_capacity = need;
    }

    if (rl_translate_keyseq(keyseq, s_keys, &keys_len))
    {
        assert(false);
        return nullptr;
    }

    return s_keys;
}

//------------------------------------------------------------------------------
// When defer_star is true and keyseq begins with '*' then the asterisk is
// stripped and target resolution is deferred until invocation.
static void clink_bind(const char* keyseq, const char* target, std::shared_ptr<tib::key_table> t, bool defer_star=false)
{
    assert(t);
    if (!t)
        return;

    assert(keyseq && *keyseq);

    int32 keys_len;
    const char* keys = clink_translate_keyseq(keyseq, keys_len);
    if (!keys)
        return;

    if (defer_star && target && *target == '*')
        t->add(keys, keys_len, tib::binding_target_func(target + 1));
    else
        clink_bind_translated(false, keys, keys_len, target, t);
}

//------------------------------------------------------------------------------
extern "C" void clink_bind(const char* keyseq, const char* target, int table)
{
    if (!get_key_table(table))
        return;
    clink_bind(keyseq, target, get_key_table(table));
}

//------------------------------------------------------------------------------
static void clink_bind_macro(const char* keyseq, const char* target, std::shared_ptr<tib::key_table> t)
{
    assert(t);
    if (!t)
        return;

    assert(keyseq && *keyseq);

    int32 keys_len;
    const char* keys = clink_translate_keyseq(keyseq, keys_len);
    if (!keys)
        return;

    char* macro = nullptr;
    if (target)
    {
        int macro_len;
        macro = (char*)malloc((2 * strlen(target)) + 1);
        if (rl_translate_keyseq(target, macro, &macro_len))
            goto out;
        target = macro;
    }

    clink_bind_translated(true, keys, keys_len, target, t);

out:
    free(macro);
}

//------------------------------------------------------------------------------
extern "C" void clink_bind_macro(const char* keyseq, const char* target, int table)
{
    if (!get_key_table(table))
        return;
    clink_bind_macro(keyseq, target, get_key_table(table));
}

//------------------------------------------------------------------------------
static void clink_bind_list(const two_strings* list, std::shared_ptr<tib::key_table> t, bool defer_star=false)
{
    assert(t);
    if (!t)
        return;

    for (int32 i = 0; list[i][0]; ++i)
        clink_bind(list[i][0], list[i][1], t, defer_star);
}

//------------------------------------------------------------------------------
extern "C" void clink_bind_list(const two_strings* list, int table)
{
    if (!get_key_table(table))
        return;
    clink_bind_list(list, get_key_table(table));
}

//------------------------------------------------------------------------------
static void init_emacs_standard_binds(bool force=false)
{
    if (s_emacs_standard_bindings && !force)
        return;

    if (!s_emacs_standard_bindings)
        init_editor_commands();

    static constexpr const char* const emacs_standard_binds[][2] = {
        // NORMAL KEY SEQUENCES
        { "\\C-@",          "set-mark" },               // Ctrl-@ (Ctrl-2)
        { "\\C-a",          "beginning-of-line" },      // Ctrl-A
        { "\\C-b",          "backward-char" },          // Ctrl-B
        { "\\C-d",          "delete-char" },            // Ctrl-D
        { "\\C-e",          "end-of-line" },            // Ctrl-E
        { "\\C-f",          "forward-char" },           // Ctrl-F
        { "\\C-g",          "abort" },                  // Ctrl-G
        // { "\\C-h",          "backward-kill-word" },     // VT sends 0x08 for Ctrl-Backspace.
        { "\\C-h",          "backward-delete-char" },   // Clink sends 0x08 for Backspace.
        { "\\C-i",          "complete" },               // Ctrl-I / TAB
        { "\\C-j",          "accept-line" },            // Ctrl-J
        { "\\C-k",          "kill-line" },              // Ctrl-K
        { "\\C-l",          "clear-screen" },           // Ctrl-L
        { "\\C-m",          "accept-line" },            // Ctrl-M / Enter
        { "\\C-n",          "next-history" },           // Ctrl-N
        { "\\C-o",          "operate-and-get-next" },   // Ctrl-O
        { "\\C-p",          "previous-history" },       // Ctrl-P
        { "\\C-q",          "quoted-insert" },          // Ctrl-Q
        { "\\C-r",          "reverse-search-history" }, // Ctrl-R
        { "\\C-s",          "forward-search-history" }, // Ctrl-S
        { "\\C-t",          "transpose-chars" },        // Ctrl-T
        { "\\C-u",          "unix-line-discard" },      // Ctrl-U
        { "\\C-v",          "quoted-insert" },          // Ctrl-V
        { "\\C-w",          "unix-word-rubout" },       // Ctrl-W
        { "\\C-y",          "yank" },                   // Ctrl-Y
        { "\\C-]",          "character-search" },       // Ctrl-]
        { "\\C-_",          "undo" },                   // Ctrl-_
        // { "\x7f",           "backward-delete-char" },   // RUBOUT / VT sends 0x7F for Backspace.
        { "\x7f",           "backward-kill-word" },     // RUBOUT / Clink sends 0x7F for Ctrl-Backspace.

        // META KEY SEQUENCES
        { "\\M-\\C-g",      "abort" },                  // Alt-Ctrl-G
        { "\\M-\\C-h",      "backward-kill-word" },     // Alt-Ctrl-H
        { "\\M-\\C-i",      "tab-insert" },             // Alt-Ctrl-I
        { "\\M-\\C-j",      "vi-editing-mode" },        // Alt-Ctrl-J
        { "\\M-\\C-l",      "clear-display" },          // Alt-Ctrl-L
        { "\\M-\\C-m",      "vi-editing-mode" },        // Alt-Ctrl-M
        { "\\M-\\C-r",      "revert-line" },            // Alt-Ctrl-R
        { "\\M-\\C-y",      "yank-nth-arg" },           // Alt-Ctrl-Y
        { "\\M-\\C-[",      "complete" },               // Alt-ESC / ESC,ESC
        { "\\M-\\C-]",      "backward-character-search" }, // Alt-Ctrl-]
        { "\\M- ",          "set-mark" },               // Alt-SPACE
        { "\\M-#",          "insert-comment" },         // Alt-#
        { "\\M-&",          "tilde-expand" },           // Alt-&
        { "\\M-*",          "insert-completions" },     // Alt-*
        { "\\M--",          "digit-argument" },         // Alt--
        { "\\M-.",          "yank-last-arg" },          // Alt-.
        { "\\M-0",          "digit-argument" },         // Alt-0
        { "\\M-1",          "digit-argument" },         // Alt-1
        { "\\M-2",          "digit-argument" },         // Alt-2
        { "\\M-3",          "digit-argument" },         // Alt-3
        { "\\M-4",          "digit-argument" },         // Alt-4
        { "\\M-5",          "digit-argument" },         // Alt-5
        { "\\M-6",          "digit-argument" },         // Alt-6
        { "\\M-7",          "digit-argument" },         // Alt-7
        { "\\M-8",          "digit-argument" },         // Alt-8
        { "\\M-9",          "digit-argument" },         // Alt-9
        { "\\M-<",          "beginning-of-history" },   // Alt-<
        { "\\M-=",          "possible-completions" },   // Alt-=
        { "\\M->",          "end-of-history" },         // Alt->
        { "\\M-?",          "possible-completions" },   // Alt-?
        { "\\M-A",          "do-lowercase-version" },   // Alt-A
        { "\\M-B",          "do-lowercase-version" },   // Alt-B
        { "\\M-C",          "do-lowercase-version" },   // Alt-C
        { "\\M-D",          "do-lowercase-version" },   // Alt-D
        { "\\M-E",          "do-lowercase-version" },   // Alt-E
        { "\\M-F",          "do-lowercase-version" },   // Alt-F
        { "\\M-G",          "do-lowercase-version" },   // Alt-G
        { "\\M-H",          "do-lowercase-version" },   // Alt-H
        { "\\M-I",          "do-lowercase-version" },   // Alt-I
        { "\\M-J",          "do-lowercase-version" },   // Alt-J
        { "\\M-K",          "do-lowercase-version" },   // Alt-K
        { "\\M-L",          "do-lowercase-version" },   // Alt-L
        { "\\M-M",          "do-lowercase-version" },   // Alt-M
        { "\\M-N",          "do-lowercase-version" },   // Alt-N
        { "\\M-O",          "do-lowercase-version" },   // Alt-O
        { "\\M-P",          "do-lowercase-version" },   // Alt-P
        { "\\M-Q",          "do-lowercase-version" },   // Alt-Q
        { "\\M-R",          "do-lowercase-version" },   // Alt-R
        { "\\M-S",          "do-lowercase-version" },   // Alt-S
        { "\\M-T",          "do-lowercase-version" },   // Alt-T
        { "\\M-U",          "do-lowercase-version" },   // Alt-U
        { "\\M-V",          "do-lowercase-version" },   // Alt-V
        { "\\M-W",          "do-lowercase-version" },   // Alt-W
        { "\\M-X",          "do-lowercase-version" },   // Alt-X
        { "\\M-Y",          "do-lowercase-version" },   // Alt-Y
        { "\\M-Z",          "do-lowercase-version" },   // Alt-Z
        { "\\M-\\",         "delete-horizontal-space" }, // Alt-\ (don't end with \ or the compiler joins lines)
        { "\\M-_",          "yank-last-arg" },          // Alt-_
        { "\\M-b",          "backward-word" },          // Alt-b
        { "\\M-c",          "capitalize-word" },        // Alt-c
        { "\\M-d",          "kill-word" },              // Alt-d
        { "\\M-f",          "forward-word" },           // Alt-f
        { "\\M-l",          "downcase-word" },          // Alt-l
        { "\\M-n",          "non-incremental-forward-search-history" }, // Alt-n
        { "\\M-p",          "non-incremental-reverse-search-history" }, // Alt-p
        { "\\M-r",          "revert-line" },            // Alt-r
        { "\\M-t",          "transpose-words" },        // Alt-t
        { "\\M-u",          "upcase-word" },            // Alt-u
        { "\\M-x",          "execute-named-command" },  // Alt-x
        { "\\M-y",          "yank-pop" },               // Alt-y
        { "\\M-~",          "tilde-expand" },           // Alt-~
        { "\\M-\x7f",       "backward-kill-word" },     // Alt-RUBOUT

        // CTRL-X KEY SEQUENCES
        { "\\C-x\\C-g",     "abort" },                  // Ctrl-X,Ctrl-G
        { "\\C-x\\C-r",     "re-read-init-file" },      // Ctrl-X,Ctrl-R
        { "\\C-x\\C-u",     "undo" },                   // Ctrl-X,Ctrl-U
        { "\\C-x\\C-x",     "exchange-point-and-mark" }, // Ctrl-X,Ctrl-X
        { "\\C-x(",         "start-kbd-macro" },        // Ctrl-X,(
        { "\\C-x)",         "end-kbd-macro" },          // Ctrl-X,)
        { "\\C-xA",         "do-lowercase-version" },   // Ctrl-X,A
        { "\\C-xB",         "do-lowercase-version" },   // Ctrl-X,B
        { "\\C-xC",         "do-lowercase-version" },   // Ctrl-X,C
        { "\\C-xD",         "do-lowercase-version" },   // Ctrl-X,D
        { "\\C-xE",         "do-lowercase-version" },   // Ctrl-X,E
        { "\\C-xF",         "do-lowercase-version" },   // Ctrl-X,F
        { "\\C-xG",         "do-lowercase-version" },   // Ctrl-X,G
        { "\\C-xH",         "do-lowercase-version" },   // Ctrl-X,H
        { "\\C-xI",         "do-lowercase-version" },   // Ctrl-X,I
        { "\\C-xJ",         "do-lowercase-version" },   // Ctrl-X,J
        { "\\C-xK",         "do-lowercase-version" },   // Ctrl-X,K
        { "\\C-xL",         "do-lowercase-version" },   // Ctrl-X,L
        { "\\C-xM",         "do-lowercase-version" },   // Ctrl-X,M
        { "\\C-xN",         "do-lowercase-version" },   // Ctrl-X,N
        { "\\C-xO",         "do-lowercase-version" },   // Ctrl-X,O
        { "\\C-xP",         "do-lowercase-version" },   // Ctrl-X,P
        { "\\C-xQ",         "do-lowercase-version" },   // Ctrl-X,Q
        { "\\C-xR",         "do-lowercase-version" },   // Ctrl-X,R
        { "\\C-xS",         "do-lowercase-version" },   // Ctrl-X,S
        { "\\C-xT",         "do-lowercase-version" },   // Ctrl-X,T
        { "\\C-xU",         "do-lowercase-version" },   // Ctrl-X,U
        { "\\C-xV",         "do-lowercase-version" },   // Ctrl-X,V
        { "\\C-xW",         "do-lowercase-version" },   // Ctrl-X,W
        { "\\C-xX",         "do-lowercase-version" },   // Ctrl-X,X
        { "\\C-xY",         "do-lowercase-version" },   // Ctrl-X,Y
        { "\\C-xZ",         "do-lowercase-version" },   // Ctrl-X,Z
        { "\\C-xe",         "call-last-kbd-macro" },    // Ctrl-X,e
        { "\\C-x\x7f",      "backward-kill-line" },     // Ctrl-X,RUBOUT
        {}
    };

    if (!s_emacs_standard_bindings)
        s_emacs_standard_bindings = std::make_shared<tib::key_table>();
    else
        s_emacs_standard_bindings->clear();

    s_emacs_standard_bindings->add("%s", tib::binding_target_func("self-insert"), true);
    clink_bind_list(emacs_standard_binds, emacs_table);
}

//------------------------------------------------------------------------------
// Mirrors vi_movement_keymap in vi_keymap.c.
static void init_vi_movement_binds(bool force=false)
{
    if (s_vi_movement_bindings && !force)
        return;

    static constexpr const char* const vi_movement_binds[][2] = {
        { "\\C-d",          "vi-eof-maybe" },
        { "\\C-e",          "emacs-editing-mode" },
        { "\\C-g",          "abort" },
        { "\\C-h",          "backward-char" },
        { "\\C-j",          "accept-line" },
        { "\\C-k",          "kill-line" },
        { "\\C-m",          "accept-line" },
        { "\\C-n",          "next-history" },
        { "\\C-p",          "previous-history" },
        { "\\C-q",          "quoted-insert" },
        { "\\C-r",          "reverse-search-history" },
        { "\\C-s",          "forward-search-history" },
        { "\\C-t",          "transpose-chars" },
        { "\\C-u",          "unix-line-discard" },
        { "\\C-v",          "quoted-insert" },
        { "\\C-w",          "vi-unix-word-rubout" },
        { "\\C-y",          "yank" },
        { "\\C-_",          "vi-undo" },
        { " ",              "forward-char" },
        { "#",              "insert-comment" },
        { "$",              "end-of-line" },
        { "%",              "vi-match" },
        { "&",              "vi-tilde-expand" },
        { "*",              "vi-complete" },
        { "+",              "next-history" },
        { ",",              "vi-char-search" },
        { "-",              "previous-history" },
        { ".",              "vi-redo" },
        { "/",              "vi-search" },
        { "0",              "beginning-of-line" },
        { "1",              "vi-arg-digit" },
        { "2",              "vi-arg-digit" },
        { "3",              "vi-arg-digit" },
        { "4",              "vi-arg-digit" },
        { "5",              "vi-arg-digit" },
        { "6",              "vi-arg-digit" },
        { "7",              "vi-arg-digit" },
        { "8",              "vi-arg-digit" },
        { "9",              "vi-arg-digit" },
        { ";",              "vi-char-search" },
        { "=",              "vi-complete" },
        { "?",              "vi-search" },
        { "A",              "vi-append-eol" },
        { "B",              "vi-prev-word" },
        { "C",              "vi-change-to" },
        { "D",              "vi-delete-to" },
        { "E",              "vi-end-word" },
        { "F",              "vi-char-search" },
        { "G",              "vi-fetch-history" },
        { "I",              "vi-insert-beg" },
        { "N",              "vi-search-again" },
        { "P",              "vi-put" },
        { "R",              "vi-replace" },
        { "S",              "vi-subst" },
        { "T",              "vi-char-search" },
        { "U",              "revert-line" },
        { "W",              "vi-next-word" },
        { "X",              "vi-rubout" },
        { "Y",              "vi-yank-to" },
        { "\\\\",           "vi-complete" },
        { "^",              "vi-first-print" },
        { "_",              "vi-yank-arg" },
        { "`",              "vi-goto-mark" },
        { "a",              "vi-append-mode" },
        { "b",              "vi-prev-word" },
        { "c",              "vi-change-to" },
        { "d",              "vi-delete-to" },
        { "e",              "vi-end-word" },
        { "f",              "vi-char-search" },
        { "h",              "backward-char" },
        { "i",              "vi-insertion-mode" },
        { "j",              "next-history" },
        { "k",              "previous-history" },
        { "l",              "forward-char" },
        { "m",              "vi-set-mark" },
        { "n",              "vi-search-again" },
        { "p",              "vi-put" },
        { "r",              "vi-change-char" },
        { "s",              "vi-subst" },
        { "t",              "vi-char-search" },
        { "u",              "vi-undo" },
        { "w",              "vi-next-word" },
        { "x",              "vi-delete" },
        { "y",              "vi-yank-to" },
        { "|",              "vi-column" },
        { "~",              "vi-change-case" },
        {}
    };

    if (!s_vi_movement_bindings)
        s_vi_movement_bindings = std::make_shared<tib::key_table>();
    else
        s_vi_movement_bindings->clear();

    clink_bind_list(vi_movement_binds, vi_movement_table);
}

//------------------------------------------------------------------------------
// Mirrors vi_insertion_keymap in vi_keymap.c.
static void init_vi_insertion_binds(bool force=false)
{
    if (s_vi_insertion_bindings && !force)
        return;

    static constexpr const char* const vi_insertion_binds[][2] = {
        { "\\C-a",          "self-insert" },
        { "\\C-b",          "self-insert" },
        { "\\C-c",          "self-insert" },
        { "\\C-d",          "vi-eof-maybe" },
        { "\\C-e",          "self-insert" },
        { "\\C-f",          "self-insert" },
        { "\\C-g",          "self-insert" },
        { "\\C-h",          "backward-delete-char" },
        { "\\C-i",          "complete" },
        { "\\C-j",          "accept-line" },
        { "\\C-k",          "self-insert" },
        { "\\C-l",          "self-insert" },
        { "\\C-m",          "accept-line" },
        { "\\C-n",          "menu-complete" },
        { "\\C-o",          "self-insert" },
        { "\\C-p",          "menu-complete-backward" },
        { "\\C-q",          "self-insert" },
        { "\\C-r",          "reverse-search-history" },
        { "\\C-s",          "forward-search-history" },
        { "\\C-t",          "transpose-chars" },
        { "\\C-u",          "unix-line-discard" },
        { "\\C-v",          "quoted-insert" },
        { "\\C-w",          "vi-unix-word-rubout" },
        { "\\C-x",          "self-insert" },
        { "\\C-y",          "yank" },
        { "\\C-z",          "self-insert" },
        { "\\e",            "vi-movement-mode" },
        { "\\C-\\\\",       "self-insert" },
        { "\\C-]",          "self-insert" },
        { "\\C-^",          "self-insert" },
        { "\\C-_",          "vi-undo" },
        { "\\C-?",          "backward-delete-char" },
        {}
    };

    if (!s_vi_insertion_bindings)
        s_vi_insertion_bindings = std::make_shared<tib::key_table>();
    else
        s_vi_insertion_bindings->clear();

    s_vi_insertion_bindings->add("%s", tib::binding_target_func("self-insert"), true);
    clink_bind_list(vi_insertion_binds, vi_insertion_table);
}

//------------------------------------------------------------------------------
static std::shared_ptr<tib::key_table> get_read_parameter_base_binds()
{
    static std::shared_ptr<tib::key_table> s_read_parameter_base_bindings;

    static constexpr const char* const read_parameter_base_binds[][2] = {
        { "\\C-c",          "*readstr-ding-cancel" },   // Ctrl-C
        { "\\C-g",          "*readstr-ding-cancel" },   // Ctrl-G
        // { "\\C-h",          "backward-kill-word" },     // VT sends 0x08 for Ctrl-Backspace.
        { "\\C-h",          "backward-delete-char" },   // Clink sends 0x08 for Backspace.
        { "\t",             "*readstr-complete" },      // TAB
        { "\\C-q",          "quoted-insert" },          // Ctrl-Q
        { "\\C-u",          "unix-line-discard" },      // Ctrl-U
        { "\\C-v",          "quoted-insert" },          // Ctrl-V
        { "\\C-w",          "unix-word-rubout" },       // Ctrl-W
        { "\\C-z",          "undo" },                   // Ctrl-Z
        { "\\C-_",          "undo" },                   // Ctrl-_
        // { "\x7f",           "backward-delete-char" },   // RUBOUT / VT sends 0x7F for Backspace.
        { "\x7f",           "backward-kill-word" },     // RUBOUT / Clink sends 0x7F for Ctrl-Backspace.

        // TODO: support for bracketed paste.

        {}
    };

    s_read_parameter_base_bindings = std::make_shared<tib::key_table>();
    s_read_parameter_base_bindings->add("%s", tib::binding_target_func("self-insert"), true);
    clink_bind_list(read_parameter_base_binds, s_read_parameter_base_bindings, true/*defer_star*/);

    const char* bindableEsc = get_bindable_esc();
    if (bindableEsc)
        clink_bind(bindableEsc, "*readstr-ding-cancel", s_read_parameter_base_bindings, true/*defer_star*/);
    if (g_default_bindings.get() == 0/*bash*/)
    {
        str<16> tmp;
        if (bindableEsc)
            tmp << bindableEsc << bindableEsc;
        else
            tmp = "\\e\\e";
        clink_bind(tmp.c_str()/*Esc,Esc*/, "*readstr-complete", s_read_parameter_base_bindings, true/*defer_star*/);
    }

    return s_read_parameter_base_bindings;
}

//------------------------------------------------------------------------------
static void init_readline_hooks()
{
    static bool s_first_time = true;

    // The Readline terminal hooks must be set even before calling
    // rl_initialize(), because it can invoke e.g. rl_fwrite_function which
    // needs to intercept some escape sequences even during initialization.
    // And reset these for each input line because of g_debug_log_terminal.
    init_rl_terminal_thunks();

    if (!s_first_time)
        return;
    s_first_time = false;

    _rl_utf8locale = 1;

    // Match completion.
    rl_lookup_match_type = lookup_match_type;
    rl_override_match_append = override_match_append;
    rl_free_match_list_hook = free_match_list_hook;
    rl_ignore_some_completions_function = host_filter_matches;
    rl_attempted_completion_function = alternative_matches;
    rl_adjust_completion_defaults = adjust_completion_defaults;
    rl_completion_word_break_hook = completion_word_break_hook;
    rl_adjust_completion_word = adjust_completion_word;
    rl_match_display_filter_func = match_display_filter_callback;
    rl_compare_lcd_func = compare_lcd;
    rl_postprocess_lcd_func = postprocess_lcd;

    // Match display.
    rl_is_exec_func = is_exec_ext;

    // Recognize both / and \\ as path separators, and normalize to \\.
    rl_backslash_path_sep = 1;
    rl_preferred_path_separator = PATH_SEP[0];

    // Quote spaces in completed filenames.
    rl_completer_quote_characters = "\"";
    rl_basic_quote_characters = "\"";

    // Same list CMD uses for quoting filenames.
    rl_filename_quote_characters = " &()[]{}^=;!%'+,`~";

    // Basic word break characters.
    // Readline does not currently use rl_basic_word_break_characters or
    // rl_basic_word_break_characters_without_backslash for anything.

    // Completer word break characters -- rl_basic_word_break_characters, with
    // backslash removed (because rl_backslash_path_sep) and without '$' or '%'
    // so we can let the match generators decide when '%' should start a word or
    // end a word (see :getwordbreakinfo()).
    // NOTE:  Due to adjust_completion_word(), this has no practical effect
    // anymore.  Word break characters are handled by cmd_word_tokeniser.
    rl_completer_word_break_characters = " \t\n\"'`@><=;|&{(,"; /* }) */

    // Completion and match display.
    rl_ignore_completion_duplicates = 0; // We'll handle de-duplication.
    rl_sort_completion_matches = 0; // We'll handle sorting.
}

//------------------------------------------------------------------------------
static void save_restore_initial_state(const bool restore)
{
    // Config variables.

    static struct {
        int32* const target;
        int32 saved;
    } c_saved_int_vars[] = {
        { &_rl_bell_preference                          },  // "bell-style"
        { &_rl_bind_stty_chars                          },  // "bind-tty-special-chars"
        { &rl_blink_matching_paren                      },  // "blink-matching-paren"
        // { &rl_byte_oriented                             },  // "byte-oriented"
        { &_rl_colored_completion_prefix                },  // "colored-completion-prefix"
        { &_rl_colored_stats                            },  // "colored-stats"
        { &rl_completion_auto_query_items               },  // "completion-auto-query-items"
        { &_rl_completion_columns                       },  // "completion-display-width"
        { &rl_completion_query_items                    },  // "completion-query-items"
        { &_rl_completion_case_fold                     },  // "completion-ignore-case"
        { &_rl_completion_case_map                      },  // "completion-map-case"
        { &_rl_completion_prefix_display_length         },  // "completion-prefix-display-length"
        { &_rl_convert_meta_chars_to_ascii              },  // "convert-meta"
        { &rl_inhibit_completion                        },  // "disable-completion"
        { &_rl_echo_control_chars                       },  // "echo-control-characters"
        { &rl_editing_mode                              },  // "editing-mode"
        { &_rl_enable_active_region                     },  // "enable-active-region"
        { &_rl_enable_bracketed_paste                   },  // "enable-bracketed-paste"
        { &_rl_enable_keypad                            },  // "enable-keypad"
        { &_rl_enable_meta                              },  // "enable-meta-key"
        { &rl_complete_with_tilde_expansion             },  // "expand-tilde"
        { &_rl_history_point_at_end_of_anchored_search  },  // "history-point-at-end-of-anchored-search"
        { &_rl_history_point_at_end_of_substring_search },  // "history-point-at-end-of-substring-search"
        { &_rl_history_preserve_point                   },  // "history-preserve-point"
        // { nullptr                                       },  // "history-size"
        { &_rl_horizontal_scroll_mode                   },  // "horizontal-scroll-mode"
        { &_rl_meta_flag                                },  // "input-meta"
        { &_rl_keyseq_timeout                           },  // "keyseq-timeout"
        { &_rl_complete_mark_directories                },  // "mark-directories"
        { &_rl_mark_modified_lines                      },  // "mark-modified-lines"
        { &_rl_complete_mark_symlink_dirs               },  // "mark-symlinked-directories"
        { &_rl_match_hidden_files                       },  // "match-hidden-files"
        { &_rl_menu_complete_prefix_first               },  // "menu-complete-display-prefix"
        { &_rl_menu_complete_wraparound                 },  // "menu-complete-wraparound"
        { &_rl_meta_flag                                },  // "meta-flag"
        { &_rl_output_meta_chars                        },  // "output-meta"
        { &_rl_page_completions                         },  // "page-completions"
        { &_rl_bell_preference                          },  // "prefer-visible-bell"
        { &_rl_print_completions_horizontally           },  // "print-completions-horizontally"
        { &_rl_revert_all_at_newline                    },  // "revert-all-at-newline"
        { &_rl_search_case_fold                         },  // "search-ignore-case"
        { &_rl_complete_show_all                        },  // "show-all-if-ambiguous"
        { &_rl_complete_show_unmodified                 },  // "show-all-if-unmodified"
        { &_rl_show_mode_in_prompt                      },  // "show-mode-in-prompt"
        { &_rl_skip_completed_text                      },  // "skip-completed-text"
        { &rl_visible_stats                             },  // "visible-stats"
    };

    for (auto& entry : c_saved_int_vars)
    {
        if (!restore)
        {
            // Save original value.
            entry.saved = *entry.target;
        }
        else
        {
            // Restore saved value.
            *entry.target = entry.saved;
        }
    }

    static struct {
        char** const target;
        char* saved;
    } c_saved_string_vars[] = {
        { &_rl_active_region_end_color                  },  // "active-region-end-color"
        { &_rl_active_region_start_color                },  // "active-region-start-color"
        { &_rl_comment_begin                            },  // "comment-begin"
        { &_rl_emacs_mode_str                           },  // "emacs-mode-string"
        { &_rl_isearch_terminators                      },  // "isearch-terminators"
        // { nullptr                                       },  // "keymap"
        { &_rl_vi_cmd_mode_str                          },  // "vi-cmd-mode-string"
        { &_rl_vi_ins_mode_str                          },  // "vi-ins-mode-string"
    };

    for (auto& entry : c_saved_string_vars)
    {
        if (!restore)
        {
            // Save original value.
            assert(!entry.saved);
            entry.saved = *entry.target ? savestring(*entry.target) : nullptr;
        }
        else
        {
            // Restore saved value.
            free(*entry.target);
            *entry.target = entry.saved ? savestring(entry.saved) : nullptr;
        }
    }
}

//------------------------------------------------------------------------------
void rl_preinit(const char* default_inputrc)
{
    _rl_default_init_file = (default_inputrc && *default_inputrc) ? default_inputrc : nullptr;

    // The "default_inputrc" file was introduced in v1.3.5, but up through
    // v1.6.0 it wasn't actually loaded properly.  And the provided one
    // had syntax errors (missing the "set" keyword), so to compensate now
    // the "set" keyword is optional in the "default_inputrc" file.
    _rl_default_init_file_optional_set = 1;
}

//------------------------------------------------------------------------------
void rl_postinit()
{
    // Override some defaults.
    _rl_bell_preference = VISIBLE_BELL;     // Because audible is annoying.
    rl_complete_with_tilde_expansion = 1;   // Since CMD doesn't understand tilde.
}

//------------------------------------------------------------------------------
// Adds Clink's own bindings to the default key tables.  The result depends
// only on the arguments, which initialise_readline() records along with the
// baseline.
static void bind_clink_keys(int32 default_bindings, const char* bindableEsc)
{
    // Bind extended keys so editing follows Windows' conventions.
    static constexpr const char* const emacs_key_binds[][2] = {
        { "\\e[1;5F",       "kill-line" },               // ctrl-end
        { "\\e[1;5H",       "backward-kill-line" },      // ctrl-home
        { "\\d",            "backward-kill-word" },      // ctrl-backspace
        { "\\C-v",          "clink-paste" },             // ctrl-v
        { "\\C-z",          "undo" },                    // ctrl-z
        { "\\C-x*",         "glob-expand-word" },        // ctrl-x,*
        { "\\C-xg",         "glob-list-expansions" },    // ctrl-x,g
        { "\\C-x\\C-e",     "edit-and-execute-command" }, // ctrl-x,ctrl-e
        { "\\C-x\\C-r",     "clink-reload" },            // ctrl-x,ctrl-r
        { "\\C-x\\C-z",     "clink-diagnostics" },       // ctrl-x,ctrl-z
        { "\\C-x\\e[27;6;90~", "clink-diagnostics-output" }, // ctrl-x,ctrl-shift-z
        { "\\M-f",          "forward-word" },            // alt-f (because of suggestions)
        { "\\M-g",          "glob-complete-word" },      // alt-g
        { "\\eOP",          "win-cursor-forward" },      // F1
        // { "\\eOQ",          "win-copy-up-to-char" },     // F2 (superseded by F2 for toggle suggestion list)
        { "\\eOR",          "win-copy-up-to-end" },      // F3
        { "\\eOS",          "win-delete-up-to-char" },   // F4
        { "\\e[15~",        "previous-history" },        // F5
        { "\\e[17~",        "win-insert-eof" },          // F6
        { "\\e[18~",        "clink-popup-history" },     // F7
        { "\\e[19~",        "history-search-backward" }, // F8
        { "\\e[20~",        "win-copy-history-number" }, // F9
        {}
    };

    static constexpr const char* const windows_emacs_key_binds[][2] = {
        { "\\C-a",          "clink-selectall-conhost" }, // ctrl-a
        { "\\C-b",          "" },                        // ctrl-b
        { "\\C-e",          "clink-expand-line" },       // ctrl-e
        { "\\C-f",          "clink-find-conhost" },      // ctrl-f
        { "\\e[27;5;77~",   "clink-mark-conhost" },      // ctrl-m (differentiated)
        { "\\e[C",          "win-cursor-forward" },      // right
        { "\t",             "old-menu-complete" },       // tab
        { "\\e[Z",          "old-menu-complete-backward" }, // shift-tab
        {}
    };

    static constexpr const char* const bash_emacs_key_binds[][2] = {
        { "\\C-a",          "beginning-of-line" },       // ctrl-a
        { "\\C-b",          "backward-char" },           // ctrl-b
        { "\\C-e",          "end-of-line" },             // ctrl-e (because of suggestions)
        { "\\C-f",          "forward-char" },            // ctrl-f (because of suggestions)
        { "\\e[27;5;77~",   "" },                        // ctrl-m (differentiated)
        { "\\e[C",          "forward-char" },            // right (because of suggestions)
        { "\t",             "complete" },                // tab
        { "\\e[Z",          "" },                        // shift-tab
        {}
    };

    static constexpr const char* const general_key_binds[][2] = {
        { "\\e[A",          "get-previous-history" },    // up
        { "\\e[B",          "get-next-history" },        // down
        { "\\e[C",          "forward-char" },            // right
        { "\\e[D",          "backward-char" },           // left
        { "\\e[F",          "end-of-line" },             // end
        { "\\e[H",          "beginning-of-line" },       // home
        { "\\e[3~",         "delete-char" },             // del
        { "\\e[2~",         "overwrite-mode" },          // ins
        { "\\e[5~",         "history-search-backward" }, // pgup
        { "\\e[6~",         "history-search-forward" },  // pgdn
        { "\\C-c",          "clink-ctrl-c" },            // ctrl-c
        { "\\e[27;5;32~",   "clink-select-complete" },   // ctrl-space
        { "\\M-a",          "clink-insert-dot-dot" },    // alt-a
        { "\\M-c",          "clink-copy-cwd" },          // alt-c
        { "\\M-h",          "clink-show-help" },         // alt-h
        { "\\M-\\C-c",      "clink-copy-line" },         // alt-ctrl-c
        { "\\M-\\C-d",      "remove-history" },          // alt-ctrl-d
        { "\\M-\\C-e",      "clink-expand-line" },       // alt-ctrl-e
        { "\\M-\\C-f",      "clink-expand-doskey-alias" }, // alt-ctrl-f
        { "\\M-\\C-k",      "add-history" },             // alt-ctrl-k
        { "\\M-\\C-n",      "clink-old-menu-complete-numbers"},// alt-ctrl-n
        { "\\e[27;8;78~",   "clink-popup-complete-numbers"},// alt-ctrl-shift-n
        { "\\M-\\C-u",      "clink-up-directory" },      // alt-ctrl-u (from Clink 0.4.9)
        { "\\M-\\C-w",      "clink-copy-word" },         // alt-ctrl-w
        { "\\eOQ",          "clink-toggle-suggestion-list" }, // F2
        { "\\e[5;5~",       "clink-up-directory" },      // ctrl-pgup (changed in Clink 1.0.0)
        { "\\e[5;7~",       "clink-popup-directories" }, // alt-ctrl-pgup
        { "\\e[1;7A",       "clink-popup-history" },     // alt-ctrl-up
        { "\\e[1;3H",       "clink-scroll-top" },        // alt-home
        { "\\e[1;3F",       "clink-scroll-bottom" },     // alt-end
        { "\\e[5;3~",       "clink-scroll-page-up" },    // alt-pgup
        { "\\e[6;3~",       "clink-scroll-page-down" },  // alt-pgdn
        { "\\e[1;3A",       "clink-scroll-line-up" },    // alt-up
        { "\\e[1;3B",       "clink-scroll-line-down" },  // alt-down
        { "\\e[1;5A",       "clink-scroll-line-up" },    // ctrl-up
        { "\\e[1;5B",       "clink-scroll-line-down" },  // ctrl-down
        { "\\e[27;5;191~",  "clink-toggle-slashes" },    // ctrl-/
        { "\\e?",           "clink-what-is" },           // alt-? (alt-shift-/)
        { "\\e[27;8;191~",  "clink-show-help" },         // ctrl-alt-? (ctrl-alt-shift-/)
        { "\\e^",           "clink-expand-history" },    // alt-^
        { "\\e[1;5D",       "backward-word" },           // ctrl-left
        { "\\e[1;5C",       "forward-word" },            // ctrl-right
        { "\\e[1;3D",       "backward-word" },           // alt-left
        { "\\e[1;3C",       "forward-word" },            // alt-right
        { "\\e[1;2A",       "cua-previous-screen-line" },// shift-up
        { "\\e[1;2B",       "cua-next-screen-line" },    // shift-down
        { "\\e[1;2D",       "cua-backward-char" },       // shift-left
        { "\\e[1;2C",       "cua-forward-char" },        // shift-right
        { "\\e[1;6D",       "cua-backward-word" },       // ctrl-shift-left
        { "\\e[1;6C",       "cua-forward-word" },        // ctrl-shift-right
        { "\\e[1;2H",       "cua-beg-of-line" },         // shift-home
        { "\\e[1;2F",       "cua-end-of-line" },         // shift-end
        { "\\e[2;5~",       "cua-copy" },                // ctrl-ins
        { "\\e[3;5~",       "kill-word" },               // ctrl-del
        { "\\e[2;2~",       "clink-paste" },             // shift-ins
        { "\\e[3;2~",       "cua-cut" },                 // shift-del
        { "\\e[27;2;32~",   "clink-shift-space" },       // shift-space
        {}
    };

    static constexpr const char* const vi_insertion_key_binds[][2] = {
        { "\\M-\\C-i",      "tab-insert" },              // alt-ctrl-i
        { "\\M-\\C-j",      "emacs-editing-mode" },      // alt-ctrl-j
        { "\\M-\\C-k",      "kill-line" },               // alt-ctrl-k
        { "\\M-\\C-m",      "emacs-editing-mode" },      // alt-ctrl-m
        { "\\C-_",          "vi-undo" },                 // ctrl--
        { "\\M-0",          "vi-arg-digit" },            // alt-0
        { "\\M-1",          "vi-arg-digit" },            // alt-1
        { "\\M-2",          "vi-arg-digit" },            // alt-2
        { "\\M-3",          "vi-arg-digit" },            // alt-3
        { "\\M-4",          "vi-arg-digit" },            // alt-4
        { "\\M-5",          "vi-arg-digit" },            // alt-5
        { "\\M-6",          "vi-arg-digit" },            // alt-6
        { "\\M-7",          "vi-arg-digit" },            // alt-7
        { "\\M-8",          "vi-arg-digit" },            // alt-8
        { "\\M-9",          "vi-arg-digit" },            // alt-9
        { "\\M-[",          "arrow-key-prefix" },        // arrow key prefix
        { "\\d",            "backward-kill-word" },      // ctrl-backspace
        {}
    };

    static constexpr const char* const vi_movement_key_binds[][2] = {
        { " ",              "forward-char" },            // space (because of suggestions)
        { "$",              "end-of-line" },             // end (because of suggestions)
        { "l",              "forward-char" },            // l (because of suggestions)
        { "v",              "edit-and-execute-command" }, // v
        { "\\M-\\C-j",      "emacs-editing-mode" },      // alt-ctrl-j
        { "\\M-\\C-m",      "emacs-editing-mode" },      // alt-ctrl-m
        {}
    };

#ifdef DEBUG
    static constexpr const char* const temporary_R_and_D[][2] = {
        { "\\C-xf",         "clink-dump-functions" },
        { "\\C-xm",         "clink-dump-macros" },
        {}
    };
#endif

    if (bindableEsc)
    {
        // REVIEW: When not using `terminal.raw_esc`, there's no clean way via
        // just key bindings to make ESC ESC do completion without interfering
        // with ESC by itself.  But binding bindableEsc,bindableEsc to
        // `complete` and unbinding bindableEsc would let ESC ESC do completion
        // as long as it's ok for ESC by itself to have no effect.
        // NOTE: When using `terminal.raw_esc`, it's expected that ESC doesn't
        // do anything by itself (except in vi mode, where there's a hack to
        // make ESC + timeout drop into vi command mode).
        clink_bind("\\M-\\C-["/*alt-ctrl-[*/, nullptr, emacs_table);
        clink_bind("\\e", nullptr, vi_insertion_table);
        clink_bind(bindableEsc, "clink-reset-line", emacs_table);
        clink_bind(bindableEsc, "vi-movement-mode", vi_insertion_table);
        if (default_bindings == 0/*bash*/)
        {
            str<16> tmp;
            tmp.concat(bindableEsc);
            tmp.concat(bindableEsc);
            clink_bind(tmp.c_str()/*Esc,Esc*/, "complete", emacs_table);
        }
    }

    clink_bind("\\e ", nullptr, emacs_table);
    clink_bind_list(general_key_binds, emacs_table);
    clink_bind_list(emacs_key_binds, emacs_table);
    clink_bind_list(bash_emacs_key_binds, emacs_table);
    if (default_bindings == 1)
        clink_bind_list(windows_emacs_key_binds, emacs_table);

#ifdef DEBUG
    clink_bind_list(temporary_R_and_D, emacs_table);
#endif

    clink_bind_list(general_key_binds, vi_insertion_table);
    clink_bind_list(general_key_binds, vi_movement_table);
    clink_bind_list(vi_insertion_key_binds, vi_insertion_table);
    clink_bind_list(vi_movement_key_binds, vi_movement_table);
}

//------------------------------------------------------------------------------
void initialise_readline(bool no_user, bool preserve_editing_mode)
{
    // Can't give a more specific scope like "Readline initialization", because
    // realloc of some things will use "Readline" and assert on label change.
    dbg_ignore_scope(snapshot, "Readline");

    int32 id;
    host_context context;
    host_get_app_context(id, context);
    const char* const state_dir = context.profile.empty() ? nullptr : context.profile.c_str();
    const char* const default_inputrc = context.default_inputrc.empty() ? nullptr : context.default_inputrc.c_str();

    // "::" was already in use as a common idiom as a comment prefix.
    // Note:  Depending on the CMD parser state and what follows the :: there
    // are degenerate cases where it causes a syntax error, so technically "rem"
    // would be more functionally correct.
    _rl_comment_begin = savestring("::");

    // CMD does not consider backslash to be an escape character (in particular,
    // it cannot escape a space).
    history_host_backslash_escape = 0;

    // Initialize globals.
    static bool s_rl_initialized = false;
    const bool initialized = s_rl_initialized;
    if (!initialized)
    {
        s_rl_initialized = true;

        static str_moveable s_default_inputrc(default_inputrc);
        rl_preinit(s_default_inputrc.c_str());

        init_readline_hooks();
        init_emacs_standard_binds();
        init_vi_movement_binds();
        init_vi_insertion_binds();

        // Clink manages showing and hiding the cursor; tib should not.
        tib::g_show_hide_cursor = false;
    }
    if (!g_tib)
    {
        // Wait until after registering the editor commands, so it doesn't
        // trigger auto-registering tib's list of commands.
        g_tib = std::make_shared<tib::input_box>();
    }
    if (!initialized)
    {
        // Do a first rl_initialize() before setting any key bindings or config
        // variables.  Otherwise it would happen when rl_module installs the
        // Readline callback, after having loaded the Lua scripts.  That would
        // mean certain key bindings would not take effect yet.  Also, Clink
        // prevents rl_init_read_line() from loading the inputrc file both so it
        // doesn't initially read the wrong inputrc file, and because
        // rl_initialize() set some default key bindings AFTER it loaded the
        // inputrc file.  Those were interfering with suppressing the
        // *-mode-string config variables.
        rl_readline_name = "clink";
        rl_initialize();

        rl_postinit();
    }

// TODO-TIB: this exists to work around rl_initialize(); it is not expected to
// continue to exist in the long term.
#ifdef TIB_TODO
#else
    // rl_initialize() gets the size from the console, so replace it with the
    // size of the active terminal.
    if (term_active())
        refresh_terminal_size();
#endif

    // Save/restore the original config variable values so that reloading the
    // inputrc doesn't have lingering or config variables values.
    const auto editing_mode = rl_editing_mode;
    save_restore_initial_state(initialized);

    // The default key tables plus Clink's own bindings depend only on these
    // conditions, which rarely change during a session.  When they match the
    // saved baseline, restoring the baseline discards any bindings added or
    // removed since then, which is much faster than rebuilding the tables.
    // Bindings from the inputrc file are applied afterwards, so they are
    // never part of the baseline.
    static bool s_has_baseline = false;
    static int32 s_baseline_default_bindings = 0;
    static const char* s_baseline_bindable_esc = nullptr;
    const int32 default_bindings = g_default_bindings.get();
    const char* const bindableEsc = get_bindable_esc();
    if (s_has_baseline &&
        s_baseline_default_bindings == default_bindings &&
        s_baseline_bindable_esc == bindableEsc)
    {
        bool ok = true;
        ok = s_emacs_standard_bindings->restore_baseline() && ok;
        ok = s_vi_movement_bindings->restore_baseline() && ok;
        ok = s_vi_insertion_bindings->restore_baseline() && ok;
        assert(ok);
    }
    else
    {
        init_emacs_standard_binds(true/*force*/);
        init_vi_movement_binds(true/*force*/);
        init_vi_insertion_binds(true/*force*/);
        bind_clink_keys(default_bindings, bindableEsc);
        s_emacs_standard_bindings->save_baseline();
        s_vi_movement_bindings->save_baseline();
        s_vi_insertion_bindings->save_baseline();
        s_baseline_default_bindings = default_bindings;
        s_baseline_bindable_esc = bindableEsc;
        s_has_baseline = true;
    }

    // Reset
    _rl_reset_region_color (0, NULL);
    _rl_reset_region_color (1, NULL);

    // Finally, load the inputrc file.
    load_user_inputrc(state_dir, no_user);

    g_bell_preference = static_cast<bell_preference>(_rl_bell_preference);

    if (rl_blink_matching_paren)
    {
        for (auto table : { emacs_table, vi_insertion_table })
        {
            clink_bind(")", "insert-close", table);
            clink_bind("]", "insert-close", table);
            clink_bind("}", "insert-close", table);
        }
    }

    if (preserve_editing_mode)
        rl_editing_mode = editing_mode;

    // Override the effect of any 'set keymap' assignments in the inputrc file.
    select_editing_key_table(true/*force*/);

    g_tib->set_read_parameter_base_bindings(get_read_parameter_base_binds());
}



//------------------------------------------------------------------------------
// This table follows the edit mode's table in the root bindings, so these
// bindings take priority over it.  See terminal/mouse_input.h for the mouse
// input encoding.
static std::shared_ptr<tib::key_table> get_mouse_bindings()
{
    static std::shared_ptr<tib::key_table> s_mouse_bindings;
    if (!s_mouse_bindings)
    {
        s_mouse_bindings = std::make_shared<tib::key_table>();
        s_mouse_bindings->add("\x1b[<%#;%#;%#M", tib::binding_target_func("mouse-input"), true);
    }
    return s_mouse_bindings;
}



//------------------------------------------------------------------------------
rl_module::rl_module()
: m_done(false)
, m_eof(false)
, m_has_pending_line(false)
{
    if (g_debug_log_terminal.get())
    {
        static bool s_first = true;
        if (s_first)
        {
            s_first = false;
            LOG("terminal size %u x %u", _rl_screenwidth, _rl_screenheight);
        }
    }

    init_readline_hooks();
}

//------------------------------------------------------------------------------
rl_module::~rl_module()
{
}

//------------------------------------------------------------------------------
bool rl_module::is_bound(const char* seq, int32 len)
{
    return g_key_dispatcher.is_bound(seq, len);
}

//------------------------------------------------------------------------------
bool rl_module::accepts_mouse_input(mouse_input_type type)
{
    // `quoted-insert` only accepts keyboard input.
    if (is_quoted_insert_pending())
        return false;

    // The F2, F4, and F9 console compatibility implementations only accept
    // keyboard input.
    if (is_char_reader_active())
        return false;

    // Reading a parameter or a numeric argument only accepts keyboard input.
    if (g_tib->is_read_parameter() || g_tib->is_numeric_argument_mode())
        return false;

    // Incremental search only accepts keyboard input.
    if (is_inc_search_history_active())
        return false;

    // Multi-key chords only accept keyboard input.
    if (g_key_dispatcher.pending_input())
        return false;

    switch (type)
    {
    case mouse_input_type::left_click:
    case mouse_input_type::drag:
        return true;
    }

    return false;
}

//------------------------------------------------------------------------------
bool rl_module::translate(const char* seq, int32 len, str_base& out)
{
    const char* bindableEsc = get_bindable_esc();
    if (!bindableEsc)
        return false;

    if (g_tib->is_numeric_argument_mode())
    {
        if (is_bindable_esc(seq, len))
        {
            // Let ESC terminate numeric arg mode (digit mode) by redirecting it
            // to 'abort'.
            if (find_abort_keyseq(out))
                return true;
        }
    }
    else if (is_quoted_insert_pending())
    {
        if (is_bindable_esc(seq, len))
        {
            out = "\x1b";
            return true;
        }
    }

    return false;
}

//------------------------------------------------------------------------------
void rl_module::set_prompt(const char* prompt, const char* rprompt, bool _redisplay, bool transient)
{
    const bool redisplay = _redisplay && (g_rl_buffer && term_active());
    assertimplies(transient, redisplay);

    str<> prev_prompt;
    str<> prev_rprompt;
    if (redisplay)
    {
        prev_prompt = m_rl_prompt.c_str();
        prev_rprompt = m_rl_rprompt.c_str();
    }

    m_rl_prompt.clear();
    m_rl_rprompt.clear();

    str_moveable left;
    {
        str<16> tmp;
        const char* prompt_color = build_color_sequence(g_color_prompt, tmp, true);
        if (prompt_color)
        {
            str<16> leading_newlines;
            while (*prompt == '\r' || *prompt == '\n')
            {
                leading_newlines.concat(prompt, 1);
                ++prompt;
            }
            left.concat(leading_newlines.c_str(), leading_newlines.length());
            left.concat(prompt_color);
            if (rprompt)
                m_rl_rprompt.concat(prompt_color);
        }
    }

    ecma48_processor_flags flags = ecma48_processor_flags::none;
    const ansi_handler term = get_current_ansi_handler();
    if (term != ansi_handler::conemu && term != ansi_handler::winterminal)
        flags |= ecma48_processor_flags::apply_title;
    left.concat(prompt);
    apply_prompt_overrides(left, transient);
    ecma48_processor(left.c_str(), &m_rl_prompt, nullptr/*cell_count*/, flags);
    if (rprompt)
        ecma48_processor(rprompt, &m_rl_rprompt, nullptr/*cell_count*/, flags);

    m_rl_prompt.concat("\x1b[m");
    if (rprompt)
        m_rl_rprompt.concat("\x1b[m");

    // This must happen before comparing to the previous prompt, which has
    // already been fixed up.
    fixup_prompt(m_rl_prompt);
    fixup_rprompt(m_rl_rprompt);

    // Remember the prompt so the host can retrieve it.
    {
        dbg_ignore_scope(snapshot, "s_last_prompt");
        s_last_prompt.clear();
        s_last_prompt.concat(m_rl_prompt.c_str(), m_rl_prompt.length());
    }

    if (!transient &&
        m_rl_prompt.equals(prev_prompt.c_str()) &&
        m_rl_rprompt.equals(prev_rprompt.c_str()))
        return;

    // Erase the existing prompt.
    int32 was_visible = false;
    if (redisplay)
    {
        was_visible = !tib::display_accumulator::active() && cursor_style(0, -1, -1);
        if (was_visible)
            show_cursor(false);
        lock_cursor(true);

        // Erase comment row if present and transient prompt.
        if (transient)
            clear_comment_row();
    }

    // Larger scope than the others to affect rl_forced_update_display().
// TODO-TIB: this won't correctly remove the comment row -- won't it?  Why not?
    rollback<bool> dmncr(g_display_manager_no_comment_row, transient || g_display_manager_no_comment_row);

    // Remember which override was applied to the prompt, so that the modmark
    // and editing mode string can match it.
    {
        dbg_ignore_scope(snapshot, "s_current_prompt_bg");
        s_current_prompt_bg = s_color_overrides[transient].prompt_bg.c_str();
    }

    // Several things need to behave differently for the transient prompt.
    transient_prompt_context tpc(transient);

    init_prompt(m_rl_prompt, m_rl_rprompt);

    // Display the prompt.
    if (redisplay)
    {
        assert(m_active);

        // This isn't quite accurate -- it's inside the redisplay check so
        // multiple set_prompt() calls with redisplay=false don't increment it
        // multiple times, but it misses a later display_readline call that
        // finishes what set_prompt() started.  I don't want to add complexity
        // just for this edge case; the measurement is good enough for now.
        g_prompt_redisplay++;

        // This is safe after init_prompt() has replaced the prompt, because
        // this measures the already-displayed prompt, not the new prompt.
        defer_clear_lines(transient);

        force_redisplay_readline();
        display_readline();

        lock_cursor(false);
        if (was_visible)
            show_cursor(true);
    }
}

//------------------------------------------------------------------------------
bool rl_module::next_line(str_base& out)
{
    if (!m_has_pending_line)
    {
        out.clear();
        return false;
    }

    out = m_pending_line.c_str();
    m_pending_line.clear();
    m_has_pending_line = false;
    return true;
}

//------------------------------------------------------------------------------
bool rl_module::is_showing_argmatchers()
{
    return !!s_argmatcher_color;
}

//------------------------------------------------------------------------------
void rl_module::initialise()
{
    init_emacs_standard_binds();
    init_vi_movement_binds();
    init_vi_insertion_binds();
}

//------------------------------------------------------------------------------
void rl_module::on_begin_line(const context& context)
{
    s_build_suggestion_hint = true;

    assert(term_active());

    m_ctrlevent = std::make_unique<ctrlevent_scope>(ctrlevent_mode::consume);

    // Parse the match colors before installing the Readline callback handler,
    // so that any error messages are printed before any prompt display
    // happens.
    parse_match_colors();

    // Readline only detects terminal size changes while its line editor is
    // active.  If the terminal size isn't what Readline thought, then update
    // it now.
    refresh_terminal_size();

    // Reset the Readline fwrite/etc functions so logging changes can take
    // effect immediately.
    init_rl_terminal_thunks();

    // set_prompt() happens after the terminal session has begun just in case
    // a prompt filter ever needs to print immediate output with ANSI escape
    // code support (esp. for diagnostic purposes).
    assert(!g_rl_buffer);
    set_prompt(context.prompt, context.rprompt, false/*redisplay*/);
    g_rl_buffer = &context.buffer;
    set_prev_inputline(context.buffer.get_buffer(), context.buffer.get_length());
    if (g_classify_words.get())
        s_classifications = &context.classifications;
    g_prompt_refilter = g_prompt_redisplay = 0; // Used only by diagnostic output.

#if 0
// TODO-TIB: proper integration for the full prompt.
    // Clink prints complete prompt lines; tib owns the final line so its
    // width participates in input wrapping and final cursor placement.
    const char* last_line = strrchr(m_rl_prompt.c_str(), '\n');
    if (last_line)
    {
        clink_write(m_rl_prompt.c_str(), int32(last_line + 1 - m_rl_prompt.c_str()));
    }
#endif

    s_input_color = build_color_sequence(g_color_input, m_input_color, true);
    s_selection_color = build_color_sequence(g_color_selection, m_selection_color, true);
    s_argmatcher_color = build_color_sequence(g_color_argmatcher, m_argmatcher_color, true);
    s_executable_color = build_color_sequence(g_color_executable, m_executable_color, true);
    s_command_color = build_color_sequence(g_color_cmd, m_command_color, true);
    s_alias_color = build_color_sequence(g_color_doskey, m_alias_color, true);
    s_arg_color = build_color_sequence(g_color_arg, m_arg_color, true);
    s_flag_color = build_color_sequence(g_color_flag, m_flag_color, true);
    s_unrecognized_color = build_color_sequence(g_color_unrecognized, m_unrecognized_color, true);
    s_none_color = build_color_sequence(g_color_unexpected, m_none_color, true);
    s_suggestion_color = build_color_sequence(g_color_suggestion, m_suggestion_color, true);
    s_histexpand_color = build_color_sequence(g_color_histexpand, m_histexpand_color, true);

    s_modmark_color = build_color_sequence(g_color_modmark, m_modmark_color, true);
    s_horizscroll_color = build_color_sequence(g_color_horizscroll, m_horizscroll_color, true);
    s_message_color = build_color_sequence(g_color_message, m_message_color, true);
    s_pager_color = build_color_sequence(g_color_interact, m_pager_color, true);
    s_sgr_hidden_color = build_color_sequence(g_color_hidden, m_sgr_hidden_color);
    s_sgr_readonly_color = build_color_sequence(g_color_readonly, m_sgr_readonly_color);
    s_sgr_command_color = build_color_sequence(g_color_cmd, m_sgr_command_color);
    s_sgr_alias_color = build_color_sequence(g_color_doskey, m_sgr_alias_color);
    s_description_color = build_color_sequence(g_color_description, m_description_color, true);
    s_filtered_color = build_color_sequence(g_color_filtered, m_filtered_color, true);
    s_arginfo_color = build_color_sequence(g_color_arginfo, m_arginfo_color, true);
    s_sgr_selected_color = build_color_sequence(g_color_selected, m_sgr_selected_color);

    if (!s_selection_color && s_input_color)
    {
        m_selection_color.format("%s\x1b[7m", s_input_color);
        s_selection_color = m_selection_color.c_str();
    }

    if (!s_suggestion_color)
    {
#ifdef AUTO_DETECT_CONSOLE_COLOR_THEME
        switch (get_console_theme())
        {
        case console_theme::light:
        case console_theme::dark:
            {
                static str<32> s_out;
                const uint8 faint = get_console_faint_text();
                s_out.format("\x1b[0;38;2;%u;%u;%um", faint, faint, faint);
                s_suggestion_color = s_out.c_str();
            }
            break;
        default:
            s_suggestion_color = "\x1b[0;90m";
            break;
        }
#else
        s_suggestion_color = "\x1b[0;90m";
#endif
    }

    if (!s_sgr_selected_color)
    {
        m_sgr_selected_color.format("0;7");
        s_sgr_selected_color = m_sgr_selected_color.c_str();
    }

    if (!s_message_color)
        s_message_color = "\x1b[m";

    // Apply the remembered history position from the previous command, if any.
    restore_sticky_search_position();

    m_done = m_has_pending_line;
    m_eof = false;

#ifndef TIB_TODO
    g_tib->initialize();
    // The border is controlled directly by clink.setborder() and is
    // automatically reset when activating a new clinkprompt script.
    vi_on_begin_line();
    g_tib->set_max_width(tib::int16_max);
    g_tib->set_max_height(tib::int16_max);
    g_tib->set_variable_height(true);

    apply_tib_color_table();

    restore_saved_history(*g_tib); // Finish operate-and-get-next.
#endif

    assert(tib::is_test_harness() || !cursor_style(0, -1, -1));
    lock_cursor(true); // Suppress cursor flicker.

    init_display_readline();
#ifdef TIB_TODO
    auto handler = [] (char* line) { rl_module::get()->done(line); };
    rl_set_rprompt(m_rl_rprompt.length() ? m_rl_rprompt.c_str() : nullptr);
    rl_callback_handler_install(m_rl_prompt.c_str(), handler);
#else
    init_prompt(m_rl_prompt, m_rl_rprompt);
    force_redisplay_readline();
    display_readline();
#endif

    lock_cursor(false);

#ifdef DEBUG
    m_active = true;
#endif
}

//------------------------------------------------------------------------------
void rl_module::on_end_line()
{
#ifdef DEBUG
    assert(m_active);
    m_active = false;
#endif

    s_suggestion.clear(false/*redraw*/);

    // End all contextual modes (clink-select-complete, execute-named-command,
    // incremental and non-incremental history search, quoted insert, vi
    // motion args, character search, etc).  This also ends the suggestion
    // list's mode; the next line's suggestion list re-establishes it on its
    // first input, if appropriate.
    g_tib->cancel_modes();
    RL_UNSETSTATE(RL_STATE_COMPLETING);

    // The line was ended externally (e.g. abort, exit, or a signal) rather
    // than accepted through run_dispatch() or accept_line().  Normal accepts
    // must not rely on this.
    if (!m_done)
        done();

    vi_on_end_line();

#ifdef DEBUG
    ignore_column_in_uninit_display_readline();
#endif

    uninit_display_readline();

    // Restore cursor shape, if necessary.
    if (is_enhanced_cursor())
    {
        const bool was_visible = !!cursor_style(0, -1, -1);
        tib::term_out(tib::c_normal_cursor, strlen(tib::c_normal_cursor));
        if (was_visible)
            tib::term_out(tib::c_hide_cursor, strlen(tib::c_hide_cursor));
    }

#ifdef USE_MEMORY_TRACKING
    // Force freeing any cached matches, to avoid the appearance of a leak.
    rl_menu_complete(-1, -1);
    rl_old_menu_complete(-1, -1);
#endif

    // When 'sticky' mode is enabled, remember the history position for the next
    // input line prompt.
    save_sticky_search_position();

    s_classifications = nullptr;
    s_input_color = nullptr;
    s_selection_color = nullptr;
    s_argmatcher_color = nullptr;
    s_executable_color = nullptr;
    s_command_color = nullptr;
    s_alias_color = nullptr;
    s_arg_color = nullptr;
    s_flag_color = nullptr;
    s_unrecognized_color = nullptr;
    s_none_color = nullptr;
    s_suggestion_color = nullptr;
    s_histexpand_color = nullptr;

    s_modmark_color = nullptr;
    s_horizscroll_color = nullptr;
    s_message_color = nullptr;
    s_pager_color = nullptr;
    s_sgr_hidden_color = nullptr;
    s_sgr_readonly_color = nullptr;
    s_sgr_command_color = nullptr;
    s_sgr_alias_color = nullptr;
    s_filtered_color = nullptr;
    s_arginfo_color = nullptr;
    s_sgr_selected_color = nullptr;

    g_rl_buffer = nullptr;

    set_prev_inputline(nullptr);

    m_ctrlevent.reset();
}

//------------------------------------------------------------------------------
void rl_module::on_need_input()
{
}

//------------------------------------------------------------------------------
// Ctrl-D on an empty input line signals EOF when cmd.ctrld_exits is enabled.
// This is checked before key binding resolution:  it applies only when Ctrl-D
// begins a new key sequence and no contextual mode other than the suggestion
// list is active, and then it supersedes whatever Ctrl-D is bound to.  In
// numeric argument mode it applies only if Ctrl-D is not bound.
static bool is_ctrld_eof(uint8 key)
{
    if (key != CTRL('D') || !g_ctrld_exits.get())
        return false;

    if (!g_tib->get_text().empty())
        return false;

    if (g_key_dispatcher.pending_input() || is_char_reader_active())
        return false;

    size_t modes = g_tib->count_modes();
    if (modes && has_suggestion_list_mode())
        --modes;
    if (modes)
        return false;

    if (g_tib->is_numeric_argument_mode())
    {
        const char seq[] = { char(CTRL('D')) };
        const auto resolved = g_tib->lookup_keyseq(tib::root_bindings, seq, sizeof(seq));
        if (resolved.outcome == tib::dispatch_outcome::match)
            return false;
    }

    return true;
}

//------------------------------------------------------------------------------
rl_module::dispatch_status rl_module::dispatch_key(uint8 key, const context& context)
{
    return run_dispatch(context, [this, key]() {
        if (g_debug_log_input_pipeline)
            LOG("INPUT rl.dispatch_key key=%d (0x%02x '%c')", key, key, key);
        if (is_ctrld_eof(key))
            done(true);
        else
            g_key_dispatcher.dispatch(key);
    });
}

//------------------------------------------------------------------------------
// Dispatches the pending key sequence after an ambiguous binding timeout.
rl_module::dispatch_status rl_module::dispatch_timeout(const context& context)
{
    return run_dispatch(context, [this]() {
        if (g_debug_log_input_pipeline)
            LOG("INPUT rl.dispatch_timeout");
        g_key_dispatcher.dispatch_timeout();
    });
}

//------------------------------------------------------------------------------
// Every dispatch into tib goes through here, so that keys and timeouts get the
// same bookkeeping, and so that this is the only place that turns tib's done
// flag into a line result.
template <typename Fn>
rl_module::dispatch_status rl_module::run_dispatch(const context& context, Fn&& fn)
{
    if (m_done)
        return m_eof ? dispatch_status::eof : dispatch_status::done;

    const bool was_force_reload_scripts = is_force_reload_scripts();
    s_matches = &context.matches;

    // Reset the scroll mode right before handling input so that "scroll
    // mode" can be deduced based on whether the most recently invoked
    // command called `console.scroll()` or `ScrollConsoleRelative()`.
    reset_scroll_mode();

    clear_pending_lastfunc();
    reset_command_states();

    fn();

    if (g_tib->count_error_messages())
    {
        end_prompt(true/*crlf*/);

        str<> out;
        out << "\n";
        for (int32 i = 0; const char* msg = g_tib->get_error_message(i); ++i)
            out << msg << "\n";
        out << "\n";
        g_tib->clear_error_messages();

        clink_write(out.c_str(), out.length());
    }

    // This is the analog of the rl_callback_handler_install handler, which
    // called rl_module::done() when Readline accepted the line.
    if (!m_done && g_tib->is_done())
        done();

    // tib doesn't set the last command for a "luafunc:" key binding.  While
    // the Lua function runs, rl.getlastcommand() needs to report what was
    // invoked before it, so updating the last command and last luafunc is
    // deferred until after the function returns.
    apply_pending_lastfunc();

    s_matches = nullptr;

    if (is_force_reload_scripts())
    {
        end_prompt(false);

        // Force a new edit line so scripts can be reloaded.
        if (!was_force_reload_scripts)
            return dispatch_status::eof;
    }

    if (m_done)
        return m_eof ? dispatch_status::eof : dispatch_status::done;
    return dispatch_status::editing;
}

//------------------------------------------------------------------------------
void rl_module::on_matches_changed(const context& context, const line_state& line, const char* needle)
{
    dbg_ignore_scope(snapshot, "rl_module needle");
    s_needle = needle;
}

//------------------------------------------------------------------------------
void rl_module::done(bool eof)
{
    assert(!m_done);
    assert(!m_has_pending_line);

    if (m_done)
        return;

    m_pending_line = eof ? nullptr : g_tib->get_text().c_str();
    m_has_pending_line = !eof;
    m_done = true;
    m_eof = eof;

    reset_tib();
}

//------------------------------------------------------------------------------
void rl_module::on_terminal_resize(int32, int32, const context& context)
{
    signal_terminal_resized();
    resize_readline_display(context.prompt, context.buffer, m_rl_prompt.c_str(), m_rl_rprompt.c_str());
}

//------------------------------------------------------------------------------
void rl_module::on_signal(int32)
{
    reset_tib();
}

//------------------------------------------------------------------------------
bool rl_module::is_quoted_insert_pending() const
{
    return g_tib->is_quoted_insert_pending();
}

//------------------------------------------------------------------------------
bool rl_module::pending_input() const
{
    return g_key_dispatcher.pending_input() || is_quoted_insert_pending();
}

//------------------------------------------------------------------------------
// Accepts the current line without dispatching any input.  This is the analog
// of Readline's rl_newline(), which used to reach done() via the
// rl_callback_handler_install handler.
void rl_module::accept_line()
{
    if (m_done)
        return;

    clink_accept_line(*g_tib, 0, nullptr, nullptr);
    done();
}
