// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "history_list.h"
#include "rl_integration.h"
#include "suggestions.h"
#include "clink_ctrlevent.h"

#include <core/base.h>
#include <core/settings.h>
#include <core/str.h>
#include <core/str_compare.h>
#include <core/log.h>
#include <assert.h>

#include <memory>

#include <core/debugheap.h>

extern "C" {
#include <readline/rldefs.h>    // Needed for HAVE_STRING in history.h.
#include <readline/history.h>
#include <readline/histlib.h>   // Depends on config.h.
}

//------------------------------------------------------------------------------
history_text g_history_original_text = history_text::original;

//------------------------------------------------------------------------------
hist_entry::hist_entry() = default;
hist_entry::~hist_entry() = default;

//------------------------------------------------------------------------------
void history_list::clear()
{
    m_index = 0;
    if (m_live == live_slot::entry)
        detach_live_entry(m_live_entry);
    m_entries.clear();
    m_dropped = 0;
    clear_saved_entry();
    m_list_generation = next_generation();
    m_search_generation = m_list_generation;
}

//------------------------------------------------------------------------------
uint32 history_list::next_generation()
{
    // Drawing from a shared counter keeps generations unique across
    // instances, so a searcher can't mistake a generation from a destroyed
    // list for a generation of a new list.
    static uint32 s_generation = 0;
    return ++s_generation;
}

//------------------------------------------------------------------------------
bool history_list::add_history(const char* line, const char* timestamp, int32* out_dropped)
{
    // Drop oldest entries to make room.  The cursor stays on the same entry,
    // unless that entry is dropped.
    int32 dropped = 0;
    while (length() >= m_capacity)
    {
        detach_live_entry(m_entries.front().get());
        m_entries.pop_front();
        if (m_index)
            --m_index;
        ++dropped;
    }
    m_dropped += dropped;
    if (out_dropped)
        *out_dropped = dropped;

    std::unique_ptr<hist_entry> e = std::make_unique<hist_entry>();
    e->m_line = line;
    if (timestamp && *timestamp)
        e->m_timestamp = timestamp;

    m_entries.emplace_back(std::move(e));
    if (!m_in_transaction)
        m_list_generation = next_generation();
    return true;
}

//------------------------------------------------------------------------------
bool history_list::remove_history(int32 index)
{
    if (index < 0 || index >= length())
        return false;

    if (m_index && m_index >= index)
        --m_index;
    detach_live_entry(m_entries[index].get());
    m_entries.erase(m_entries.begin() + index);
    if (!m_in_transaction)
        m_list_generation = next_generation();
    return true;
}

//------------------------------------------------------------------------------
void history_list::set_capacity(int32 capacity)
{
    m_capacity = max(1, min(c_max_capacity, capacity));
}

//------------------------------------------------------------------------------
history_list_transaction history_list::start_transaction()
{
    m_list_generation = next_generation();
    return history_list_transaction(m_in_transaction);
}

//------------------------------------------------------------------------------
void history_list::reset_cursor()
{
    m_index = length();
    history_prev_use_curr = 0;
}

//------------------------------------------------------------------------------
bool history_list::set_index(int32 index)
{
    if (index < 0 || index > length())
        return false;

    m_index = index;
    return true;
}

//------------------------------------------------------------------------------
const hist_entry* history_list::get_entry(int32 index) const
{
    if (index < 0 || index >= m_entries.size())
        return nullptr;

    return m_entries[index].get();
}

//------------------------------------------------------------------------------
const char* history_list::get_line(int32 index, history_text use) const
{
    if (index < 0 || index >= m_entries.size())
        return nullptr;

    return get_line(*m_entries[index], use);
}

//------------------------------------------------------------------------------
const char* history_list::get_line(const hist_entry& entry, history_text use) const
{
    // history_text::original always gets the original text, regardless of
    // g_history_original_text.
    const bool edited = (use < g_history_original_text && use < history_text::original);
    if (edited)
    {
        // The live entry's edits are in the input line.
        if (m_live == live_slot::entry && &entry == m_live_entry && g_tib)
            return g_tib->get_text().c_str();

        if (entry.m_undo)
        {
            if (const tib::cstring* text = entry.m_undo->get_current_text())
                return text->c_str();
        }
    }

    return entry.m_line.get();
}

//------------------------------------------------------------------------------
void history_list::detach_live_entry(const hist_entry* entry)
{
    // The input line still holds the entry's text and undo history, but the
    // entry is going away, so its edits will be discarded when the input line
    // navigates elsewhere.
    if (entry && m_live == live_slot::entry && m_live_entry == entry)
    {
        m_live = live_slot::detached;
        m_live_entry = nullptr;
    }
}

//------------------------------------------------------------------------------
void history_list::navigate_to(int32 index)
{
    if (!set_index(index))
        return;

    hist_entry* const target = (m_index < length()) ? m_entries[m_index].get() : nullptr;
    if (target ? (m_live == live_slot::entry && m_live_entry == target) : (m_live == live_slot::new_line))
        return;

    // The target's text and undo history.  The end of history is the saved
    // entry, if any.
    hist_entry* const source = target ? target : m_saved.get();
    tib::undo_history incoming;
    const char* text = "";
    if (source)
    {
        if (source->m_undo)
        {
            incoming = std::move(*source->m_undo);
            source->m_undo.reset();
        }
        text = source->m_line.get();
    }

    // Leaving the new input line saves its text.
    std::unique_ptr<hist_entry> saved;
    if (m_live == live_slot::new_line)
    {
        assert(target);
        saved = std::make_unique<hist_entry>();
        saved->m_line = g_tib->get_text().c_str();
    }

    tib::undo_history outgoing = g_tib->exchange_undo_history(std::move(incoming), text);

    // Store the outgoing undo history with the slot it belongs to, while it
    // has edits.
    switch (m_live)
    {
    case live_slot::new_line:
        if (outgoing.is_modified())
            saved->m_undo = std::make_unique<tib::undo_history>(std::move(outgoing));
        m_saved = std::move(saved);
        break;
    case live_slot::entry:
        {
            // Text can differ without undoable changes, for example after the
            // undo history is cleared.
            const tib::cstring* current = outgoing.get_current_text();
            if (outgoing.is_modified() ||
                (current && strcmp(current->c_str(), m_live_entry->m_line.get()) != 0))
                m_live_entry->m_undo = std::make_unique<tib::undo_history>(std::move(outgoing));
        }
        break;
    case live_slot::detached:
        break;
    }

    if (target)
    {
        m_live = live_slot::entry;
        m_live_entry = target;
    }
    else
    {
        m_live = live_slot::new_line;
        m_live_entry = nullptr;
        m_saved.reset();
    }
}

//------------------------------------------------------------------------------
void history_list::navigate_to_empty_new_line()
{
    // Moving to the new input line keeps any edits to the live entry; then the
    // new input line is replaced with an empty line, discarding its undo
    // history.
    clear_saved_entry();
    navigate_to(length());
    g_tib->exchange_undo_history(tib::undo_history(), "");
}

//------------------------------------------------------------------------------
int32 history_list::get_live_index() const
{
    switch (m_live)
    {
    case live_slot::new_line:
        return length();
    case live_slot::entry:
        for (int32 i = length(); i-- > 0;)
        {
            if (m_entries[i].get() == m_live_entry)
                return i;
        }
        assert(false);
        break;
    }
    return -1;
}

//------------------------------------------------------------------------------
bool history_list::is_modified(int32 index) const
{
    const hist_entry* const entry = get_entry(index);
    if (!entry)
        return false;
    if (m_live == live_slot::entry && entry == m_live_entry)
        return is_live_modified();
    return !!entry->m_undo;
}

//------------------------------------------------------------------------------
bool history_list::is_live_modified() const
{
    return (m_live == live_slot::entry && g_tib && g_tib->get_undo_history().is_modified());
}

//------------------------------------------------------------------------------
void history_list::end_edit()
{
    // The input line's undo history belongs to the live slot, and is discarded
    // when the input line is reset; so a live entry is reverted.  Other edited
    // entries keep their edits until the list is cleared.
    m_live = live_slot::new_line;
    m_live_entry = nullptr;
    clear_saved_entry();
}

//------------------------------------------------------------------------------
void history_list::clear_saved_entry()
{
    m_saved.reset();
}

//------------------------------------------------------------------------------
std::unique_ptr<hist_entry> history_list::take_saved_entry()
{
    return std::move(m_saved);
}


//------------------------------------------------------------------------------
bool history_list::save_entry(const char* line)
{
    assert(!m_saved);
    if (m_saved)
        return false;

    m_saved = std::make_unique<hist_entry>();
    m_saved->m_line = line;
    return true;
}

//------------------------------------------------------------------------------
bool history_list::save_entry(std::unique_ptr<hist_entry> saved)
{
    assert(!m_saved);
    if (m_saved)
        return false;

    m_saved = std::move(saved);
    return true;
}

//------------------------------------------------------------------------------
void history_searcher::clear()
{
    m_needle.clear();
    m_mode = history_search_mode::anchored;
    m_caret = 0;
    m_last_found.clear();
    m_has_last_found = false;
}

//------------------------------------------------------------------------------
void history_searcher::sync(const history_list& list)
{
    // Clearing the list discards all search state.
    if (m_search_generation != list.get_search_generation())
    {
        clear();
        m_search_generation = list.get_search_generation();
    }

    // Changing the list's entries invalidates the last found line.
    if (m_has_last_found && m_list_generation != list.get_list_generation())
    {
        m_last_found.clear();
        m_has_last_found = false;
    }
}

//------------------------------------------------------------------------------
void history_searcher::init(const history_list& list, const char* line, int32 caret, history_search_mode mode, bool start_new)
{
    sync(list);

    assert(caret >= 0);
    caret = max(0, caret);
    if (start_new || mode != m_mode)
        m_caret = caret;
    if (mode != m_mode)
    {
        m_last_found.clear();
        m_has_last_found = false;
    }
    m_mode = mode;

    // nullptr for line means reuse the existing needle.
    if (!line)
        return;

    m_needle.clear();
    m_last_found.clear();
    m_has_last_found = false;
    const auto len = str_len(line);
    const bool prefix = mode == history_search_mode::anchored || mode == history_search_mode::substring;
    m_needle.concat(line, prefix ? min<uint32>(caret, len) : len);
}

//------------------------------------------------------------------------------
bool history_searcher::has_search_string() const
{
    return !m_needle.empty();
}

//------------------------------------------------------------------------------
int32 history_searcher::search(const history_list& list, int32 start, int32 direction, int32& begin_pos, int32& end_pos, bool next)
{
    sync(list);

    const bool incremental = (m_mode == history_search_mode::incremental);
    if (!has_search_string())
    {
        if (incremental)
        {
            // Empty incremental search string is a no-op.
            begin_pos = end_pos = m_caret;
            return start;
        }
failed:
        begin_pos = 0;
        end_pos = 0;
        return -1;
    }

    const bool substring = (m_mode != history_search_mode::anchored);
    // The last found line is a copy, because edited text can be freed when
    // its entry is edited again.
    const char* skip = (incremental ? list.get_line(start, m_use) :
                        m_has_last_found ? m_last_found.c_str() : nullptr);
    bool first = incremental;
    while (true)
    {
        if (clink_is_signaled())
        {
            begin_pos = 0;
            end_pos = 0;
            return -1;
        }

        if (!first)
            start += direction;

        // Get the candidate line.
        const char* line = list.get_line(start, m_use);
        if (!line)
        {
            // The new input position is past the last history entry.
            if (first && start == list.length())
            {
                first = false;
                continue;
            }
            goto failed;
        }

        // Skip past duplicates.
        if (!first && skip && strcmp(line, skip) == 0)
            continue;

        // Compare the search string with the candidate line.
        bool match = false;
        if (substring)
        {
            const char* begin = line;
            const char* end = nullptr;
            if (first)
            {
                str_iter caret(line + min<int32>(m_caret, str_len(line)));
                if (direction < 0)
                {
                    if (!next)
                        caret.next();
                    end = caret.get_pointer();
                }
                else
                {
                    if (next)
                        caret.next();
                    begin = caret.get_pointer();
                }
            }

            for (str_iter iter = end ? str_iter(begin, end - begin) : str_iter(begin); iter.more(); iter.next())
            {
                const auto pos = int32(iter.get_pointer() - line);
                // Bound candidate starts, but let matches extend past the bound.
                str_iter candidate(iter.get_pointer());
                str_iter needle(m_needle.c_str());
                str_compare(candidate, needle);
                if (!needle.more())
                {
                    match = true;
                    end_pos = int32(candidate.get_pointer() - line);
                    begin_pos = pos;
                    // Backwards search keeps going to make sure it gets the
                    // last match on the line.
                    if (direction >= 0)
                        break;
                }
            }
        }
        else
        {
            const auto cmp = str_compare(line, m_needle.c_str());
            match = (cmp < 0 || cmp == m_needle.length());
            begin_pos = 0;
            end_pos = m_needle.length();
        }

        if (match)
        {
            m_last_found = line;
            m_has_last_found = true;
            m_list_generation = list.get_list_generation();
            m_caret = begin_pos;
            return start;
        }

        first = false;
    }
}

//------------------------------------------------------------------------------
const hist_entry* history_list::get_saved_entry() const
{
    return m_saved.get();
}

//------------------------------------------------------------------------------
void clear_history()
{
    history_list* list = history_list::get();

    if (list)
        list->clear();

    history_prev_use_curr = 0;

    free(const_cast<char*>(history_event_lookup_cache.search_string));
    memset(&history_event_lookup_cache, 0, sizeof(history_event_lookup_cache));
}

//------------------------------------------------------------------------------
void replace_from_history(int32 history_index)
{
    history_list* list = history_list::get();
    list->navigate_to(history_index);
    suppress_suggestions();
}

//------------------------------------------------------------------------------
extern "C" int get_history_base()
{
    history_list* list = history_list::get();
    return list ? list->get_base() : 1;
}

//------------------------------------------------------------------------------
extern "C" int get_history_length()
{
    history_list* list = history_list::get();
    return list ? list->length() : 0;
}

//------------------------------------------------------------------------------
extern "C" int get_history_offset()
{
    history_list* list = history_list::get();
    return list ? list->get_index() : 0;
}

//------------------------------------------------------------------------------
extern "C" void set_history_offset(int32 history_index)
{
    history_list* list = history_list::get();
    if (list)
        list->set_index(history_index);
}

//------------------------------------------------------------------------------
extern "C" const char* get_history_line(int32 history_index)
{
    history_list* list = history_list::get();
    if (!list)
        return 0;
    history_index -= list->get_base();
    return list->get_line(history_index, history_text::general);
}

//------------------------------------------------------------------------------
// Replaces Readline's _hs_history_search(string, -1, -1, flags) for
// get_history_event() in histexpand.c:  searches backward from the current
// history offset (inclusive).  Anchored searches match only at the start of a
// line; otherwise finds the last occurrence in a line.  On success, sets the
// history offset to the matching entry and returns the byte offset of the
// match within the line.  Otherwise returns -1 and leaves the history offset
// unchanged.
extern "C" int search_history_for_expansion(const char* string, int anchored)
{
    history_list* list = history_list::get();
    if (!list || !string || !*string)
        return -1;

    const int32 length = list->length();
    if (length <= 0)
        return -1;

    // History expansion event searches are case sensitive.
    str_compare_scope compare(str_compare_scope::exact, false/*fuzzy_accent*/);

    // Use a separate searcher so the interactive search state is unaffected.
    history_searcher searcher(history_text::general);
    const auto mode = anchored ? history_search_mode::anchored : history_search_mode::noninc;
    searcher.init(*list, string, str_len(string), mode);

    // Non-incremental searches advance before comparing, so start one past
    // the entry where the search should begin.
    const int32 start = min(list->get_index(), length - 1) + 1;

    int32 begin_pos;
    int32 end_pos;
    const int32 found = searcher.search(*list, start, -1, begin_pos, end_pos);
    if (found < 0)
        return -1;

    list->set_index(found);
    return begin_pos;
}
