#pragma once

#include <core/base.h>
#include <core/str.h>
#include <vector>

class line_buffer;
typedef struct _history_expansion history_expansion;

namespace tib { struct border_definition; }

void fixup_prompt(str_moveable& prompt);
void fixup_rprompt(str_moveable& rprompt);
bool has_modmark();

extern "C" void init_display_readline(void);
extern "C" void uninit_display_readline(void);
extern "C" int32 is_display_readline_initialized(void);
extern "C" int32 is_display_readline_displayed(void);

#ifdef DEBUG
void ignore_column_in_uninit_display_readline();

// Diagnostics for `clink reflowtest`:  each resize_readline_display() call is
// recorded in a ring buffer.  g_dbg_resize_count is the total number of calls.
struct dbg_resize_record
{
    int16           old_width;      // Terminal width when the display was last updated.
    int16           new_width;      // Terminal width used for measuring.
    int16           cursor_x;       // Cursor position observed before measuring,
    int16           cursor_y;       // or -1 if unavailable.
    int32           prefix_rows;    // Rows measured for the prompt prefix.
    int32           tib_rows;       // Rows measured by tib's get_reflowed_cursor_row().
    int32           cursor_line;    // Rows the cursor was moved up.
    bool            trailing_space; // The trailing space workaround added a row.
    int32           actual_top;     // Set by g_dbg_resize_hook, else -1.
    int32           window_top;     // Set by g_dbg_resize_hook, else -1.
};
constexpr int32 c_dbg_resize_records = 64;
extern dbg_resize_record g_dbg_resize_records[c_dbg_resize_records];
extern volatile long g_dbg_resize_count;

// If set, called with the record before the cursor is moved, so the caller can
// inspect the console (e.g. to find the actual top row of the prompt after the
// terminal reflowed it) and fill in actual_top.
extern void (*g_dbg_resize_hook)(dbg_resize_record& record);
#endif

//------------------------------------------------------------------------------
// Describes the most recently displayed prompt and input line.  The rows are
// relative to the origin row, which is the first row after the prompt prefix.
// The origin row itself isn't known; it can only be deduced by subtracting
// cursor_row from the current cursor position.
//
// The default values describe the state before anything is displayed:  an empty
// prompt with one input row at the cursor.
struct displayed_prompt
{
    str_moveable    prefix;             // The strings that were displayed.
    str_moveable    prompt;
    str_moveable    rprompt;
    int32           screen_width = 0;   // Terminal width when they were displayed.
    int32           prefix_rows = 0;    // Rows above the origin row.
    int32           input_offset = 0;   // Rows from the origin row to the input text.
    int32           input_rows = 1;     // Rows from the input text through the bottom border.
    int32           cursor_row = 0;     // Rows from the origin row to the last tracked cursor position.
};

struct input_area_columns
{
    int32           screen_cols;    // Terminal width.
    int32           left;           // First column of the inner input area.
    int32           width;          // Width of the inner input area.
    int32           left_border;    // Width of the left border column.
    int32           right_border;   // Width of the right border column.
};

bool is_display_readline_busy();
void move_to_caret_position(bool force_column=false);
extern "C" void move_to_end_of_display(int cr);
int get_input_height();
void get_input_area_columns(input_area_columns& area);
void get_inner_input_columns(int32& left, int32& width);
int get_relative_cursor_row();
const displayed_prompt& get_displayed_prompt();
int get_relative_cursor_column();
void refresh_terminal_size();
void clear_to_end_of_screen_on_next_display();
void set_history_expansions(history_expansion* list=nullptr);
void force_comment_row(const char* text);
bool translate_xy_to_readline(uint32 x, uint32 y, int32& pos, bool clip=false);
COORD measure_readline_display(const char* prompt=nullptr, const char* buffer=nullptr);
COORD measure_readline_display(const char* prompt, const char* buffer, size_t len);
SHORT calc_max_y_scroll_pos(SHORT y);

extern "C" void clear_comment_row();
int32 count_prompt_lines(const char* text, int32 width, int32 new_width);
void defer_clear_lines(bool transient);

extern bool g_display_manager_no_comment_row;

//------------------------------------------------------------------------------
// All the various ways of resetting or beginning a new prompt and input line
// display, explained:

// Finishes the current prompt and input line:  applies the transient prompt
// (if any), erases the comment row, and moves the cursor to the end of the
// display.  Then nothing is considered displayed, so output can be printed
// safely.
//
//      crlf > 0    Also moves to a new line.
//      crlf == 0   Leaves the cursor at the end of the display.
//      crlf < 0    Also moves to a new line, and nothing more can be
//                  displayed until the next input line begins.  This is for
//                  when the input line has been accepted.
//
// Call this before a command or script prints output while editing.  To show
// the prompt again afterwards, call force_redisplay_readline().
void end_prompt(int32 crlf=1);

// Ends the prompt and input line in response to a signal.  This moves to the
// row below the input line, and erases the rest of the screen (e.g. comment
// row, suggestion list, or select-complete list).
void end_prompt_for_signal();

// Resets the display state so that nothing is considered displayed, and the
// next display starts at the cursor.  This doesn't move the cursor or erase
// anything.
//
// Call this after the cursor is already where the next display should start;
// e.g. when beginning a new input line, or after clearing the screen.  To
// print output below the current input line, call end_prompt() instead.
extern "C" void reset_display_readline(void);

// Forgets where the prompt and input line are on the screen, without moving
// the cursor or erasing anything, and makes the next display print a whole
// new prompt at the cursor.  This is intended for use when printing debugging
// strings; it prevents the next display from overwriting the diagnostic
// output, and prevents the next display from being garbled.  It is not for
// use by any normal release code.
void forget_display(const char* marker_text=nullptr);

//------------------------------------------------------------------------------
// All the various ways of triggering updating the display, explained:

// Updates the display immediately, only printing what changed.  This may run
// Lua scripts, e.g. to classify the input line.  This does nothing if a
// display is already in progress, or if a signal (e.g. Ctrl-Break) is being
// handled.
void display_readline();

// Updates the display only if want_redisplay_readline() was called, otherwise
// this does nothing.  This flushes explicit requests for deferred redisplay,
// but does not otherwise cause a redisplay.
void maybe_redisplay_readline();

// Requests a display update, but doesn't update it yet.  The update happens
// in the next display_readline() or maybe_redisplay_readline().  There are
// some code paths that only redisplay if one has been specifically requested,
// avoiding the full analysis of deducing whether anything changed.  This is
// part of optimizing performance of display updates, since even to check
// whether anything changed, it's necessary to run Lua code:  word breaker,
// argmatchers, classifiers, hinters.  It's advantageous to avoid those when
// unnecessary.
void want_redisplay_readline();

// Makes the next display print everything, including all lines of the prompt,
// even if nothing changed.  This doesn't update the display yet, and doesn't
// move the cursor.  A caller is responsible for making sure the cursor is at
// the right place to start a new prompt.
void force_redisplay_readline();

// Same as display_readline(), but also keeps the current command from
// deactivating the mark.  This doesn't force printing everything; for that,
// call force_redisplay_readline() first.
//
// Call this from commands that only refresh the display, so that they don't
// affect the selected region.
void refresh_input_line();

// Responds to the terminal being resized:  figures out where the terminal's
// reflow moved the top of the prompt, erases from there to the end of the
// screen, and displays the prompt and input line again.
//
// Only call this in response to a terminal resize.  Resizes are deferred
// until they settle, so to handle a pending one early, call
// flush_pending_terminal_resize() instead.
void resize_readline_display(const char* prompt, const line_buffer& buffer, const char* _prompt, const char* _rprompt);



//------------------------------------------------------------------------------
#define DOC_HYPERLINK_AUTOSUGGEST "https://chrisant996.github.io/clink/clink.html#gettingstarted_autosuggest"

//------------------------------------------------------------------------------
#define BIT_PROMPT_PROBLEM          (0x01)
#define BIT_PROMPT_MAYBE_PROBLEM    (0x02)
struct prompt_problem_details
{
    int32           type;
    str_moveable    code;
    int32           offset;
};
int32 prompt_contains_problem_codes(const char* prompt, std::vector<prompt_problem_details>* out=nullptr);

//------------------------------------------------------------------------------
// IMPORTANT:  Don't overlap with any FACE_* definitions in tib_display.h!
//
// WARNING:  PRE-DEFINED FACE IDS MUST BE IN 1..127; THE RANGE 128..255 IS FOR
// CUSTOM LUA CLASSIFICATION FACE IDS.

constexpr char FACE_SPACE           = ' ';      // Which is tib::FACE_DEFAULT.

constexpr char FACE_MODMARK         = '*';
constexpr char FACE_MESSAGE         = '(';
constexpr char FACE_HISTEXPAND1     = '!';
constexpr char FACE_HISTEXPAND2     = '?';

constexpr char FACE_OTHER           = 'o';
constexpr char FACE_UNRECOGNIZED    = 'u';
constexpr char FACE_EXECUTABLE      = 'x';
constexpr char FACE_COMMAND         = 'c';
constexpr char FACE_ALIAS           = 'd';
constexpr char FACE_ARGMATCHER      = 'm';
constexpr char FACE_ARGUMENT        = 'a';
constexpr char FACE_FLAG            = 'f';
constexpr char FACE_NONE            = 'n';

//------------------------------------------------------------------------------
// The display_accumulator can be disabled:
// In release builds with `set CLINK_NO_DISPLAY_ACCUMULATOR=1`.
// Or in debug builds also with `set DEBUG_NO_DISPLAY_ACCUMULATOR=1`.
void init_display_accumulator();

//------------------------------------------------------------------------------
extern FILE* const thunk_null_stream;
extern FILE* const thunk_out_stream;
void terminal_fwrite_thunk(FILE* stream, const char* chars, int32 char_count);
void terminal_log_fwrite_thunk(FILE* stream, const char* chars, int32 char_count);
void terminal_fflush_thunk(FILE* stream);
void init_rl_terminal_thunks();

//------------------------------------------------------------------------------
void clink_set_border(const tib::border_definition* b, bool transient=false);
const tib::border_definition* clink_get_border(bool transient=false);

//------------------------------------------------------------------------------
// Reduces an SGR string to only the parameters for the background color it
// ends up with.  Returns false if that's the default background color.
bool normalize_sgr_background(const char* sgr, str_base& out);
// Replaces the default background color with bg in a color definition, which is
// either SGR parameters or a string of SGR escape codes.
void override_sgr_background(const char* sgr, const char* bg, str_base& out);
// Replaces the default background color with bg in text that may contain SGR
// escape codes.
void override_text_background(const char* text, const char* bg, str_base& out);

//------------------------------------------------------------------------------
// Override colors.  Each is SGR parameters that replace the default background
// color in one area.  Null or empty means there's no override for that area.
struct color_overrides
{
    const char*     sparse_bg = nullptr;        // The blank line added when prompt.spacing = sparse.
    const char*     prompt_prefix_bg = nullptr; // The multiline prompt prefix, minus the last line.
    const char*     prompt_bg = nullptr;        // The last line of the prompt.
    const char*     rprompt_bg = nullptr;       // The right side prompt.
    const char*     input_bg = nullptr;         // The input area.
};

// Replaces the color overrides; nullptr clears them.  The prompt overrides
// are applied by rl_module::set_prompt(), and only take effect the next time
// a prompt is set.
void clink_set_color_overrides(const color_overrides* overrides, bool transient=false);
// Returns false if there are no overrides.  The pointers are valid until the
// next call to clink_set_color_overrides().
bool clink_get_color_overrides(color_overrides& out, bool transient=false);
// These apply the input_bg override.  They return the input pointer if there's
// no override, otherwise out.c_str().
// They automatically use the current transient_prompt_context.
const char* apply_override_input_background(const char* sgr, str_base& out);
const char* apply_override_input_background_to_text(const char* text, str_base& out);

//------------------------------------------------------------------------------
// Transient prompt context.
class transient_prompt_context
{
public:
                    transient_prompt_context(bool is_transient);
                    ~transient_prompt_context();
    static bool     is_transient();
private:
    void            maybe_apply_border();
    void            maybe_apply_colors();
private:
    bool            m_was_transient;
    bool            m_switching;
};
