// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#include "pch.h"
#include "history_list.h"
#include "rl_integration.h"
#include "suggestions.h"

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
void history_list::clear()
{
    m_index = 0;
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
const char* history_list::get_line(int32 index) const
{
    if (index < 0 || index >= m_entries.size())
        return nullptr;

    return m_entries[index]->m_line.get();
}

//------------------------------------------------------------------------------
void history_list::clear_saved_entry()
{
    m_saved.reset();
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
void history_searcher::clear()
{
    m_needle.clear();
    m_mode = history_search_mode::anchored;
    m_caret = 0;
    m_last_found = nullptr;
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
    if (m_last_found && m_list_generation != list.get_list_generation())
        m_last_found = nullptr;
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
        m_last_found = nullptr;
    m_mode = mode;

    // nullptr for line means reuse the existing needle.
    if (!line)
        return;

    m_needle.clear();
    m_last_found = nullptr;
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
    const char* skip = incremental ? list.get_line(start) : m_last_found;
    bool first = incremental;
    while (true)
    {
        // TODO: check for signaled.

        if (!first)
            start += direction;

        // Get the candidate line.
        const char* line = list.get_line(start);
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
static void replace_from_history(const hist_entry* entry)
{
    history_list* unsave_list = nullptr;
    if (!entry)
    {
        unsave_list = history_list::get();
        entry = unsave_list->get_saved_entry();
    }
    assert(entry);
    if (!entry)
        return;

    const char* line = entry->m_line.get();

    // TODO: replace line and undo list; but for now, just replace the line as
    // an undoable step.
    g_tib->begin_undo_group();
    g_tib->remove_text(0, -1);
    g_tib->insert_text(line);
    // TODO: might need to set caret here in order for undo to work intuitively.
    g_tib->end_undo_group();

    if (unsave_list)
        unsave_list->clear_saved_entry();
}

//------------------------------------------------------------------------------
void replace_from_history(int32 history_index)
{
    history_list* list = history_list::get();
// TODO: need to track history search index and use that.
    const auto old_index = list->get_index();

    list->set_index(history_index);
    history_index = list->get_index();

    if (old_index == history_index)
        return;

    const auto history_length = list->length();
    const hist_entry* entry = nullptr;

    if (history_length != history_index)
    {
        if (old_index == list->length())
        {
            // TODO: undo stack.
            list->save_entry(g_tib->get_text().c_str());
        }
        entry = list->get_entry(history_index);
    }

    replace_from_history(entry);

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
    return list->get_line(history_index);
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
    history_searcher searcher;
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
