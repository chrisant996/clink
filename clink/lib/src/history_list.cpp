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
    clear_saved_entry();
    m_needle.clear();
    m_search_mode = history_search_mode::anchored;
    m_search_caret = 0;
    m_last_found = nullptr;
}

//------------------------------------------------------------------------------
bool history_list::add_history(const char* line, const char* timestamp)
{
    if (length() >= c_max_capacity)
        return false;

    std::unique_ptr<hist_entry> e = std::make_unique<hist_entry>();
    e->m_line = line;
    if (timestamp && *timestamp)
        e->m_timestamp = timestamp;

    m_entries.emplace_back(std::move(e));
    m_last_found = nullptr;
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
    m_last_found = nullptr;
    return true;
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
void history_list::init_search(const char* line, int32 caret, history_search_mode mode, bool start_new)
{
    assert(caret >= 0);
    caret = max(0, caret);
    if (start_new || mode != m_search_mode)
        m_search_caret = caret;
    if (mode != m_search_mode)
        m_last_found = nullptr;
    m_search_mode = mode;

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
bool history_list::has_search_string() const
{
    return !m_needle.empty();
}

//------------------------------------------------------------------------------
int32 history_list::search(int32 start, int32 direction, int32& begin_pos, int32& end_pos, bool next) const
{
    const bool incremental = (m_search_mode == history_search_mode::incremental);
    if (!has_search_string())
    {
        if (incremental)
        {
            // Empty incremental search string is a no-op.
            begin_pos = end_pos = m_search_caret;
            return start;
        }
failed:
        begin_pos = 0;
        end_pos = 0;
        return -1;
    }

    const bool substring = (m_search_mode != history_search_mode::anchored);
    const char* skip = incremental ? get_line(start) : m_last_found;
    bool first = incremental;
    while (true)
    {
        // TODO: check for signaled.

        if (!first)
            start += direction;

        // Get the candidate line.
        const char* line = get_line(start);
        if (!line)
        {
            // The new input position is past the last history entry.
            if (first && start == length())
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
            size_t length = -1;
            if (first)
            {
                str_iter caret(line + min<int32>(m_search_caret, str_len(line)));
                if (direction < 0)
                {
                    if (!next)
                        caret.next();
                    length = caret.get_pointer() - line;
                }
                else
                {
                    if (next)
                        caret.next();
                    begin = caret.get_pointer();
                }
            }

            for (str_iter iter(begin, length); iter.more(); iter.next())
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
            m_search_caret = begin_pos;
            return start;
        }

        first = false;
    }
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
