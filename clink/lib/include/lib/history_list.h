// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

#pragma once

#include <core/auto_free_str.h>
#include <core/str.h>
#include <core/str_iter.h>
#include <core/singleton.h>

#include <deque>
#include <memory>

class history_list_transaction;

//------------------------------------------------------------------------------
struct hist_entry
{
    auto_free_str               m_line;
    auto_free_str               m_timestamp;
    // TODO: pointer to undo stack.
    void*                       m_undo = nullptr;
};

//------------------------------------------------------------------------------
typedef std::deque<std::unique_ptr<hist_entry>> history_entries;

enum class history_search_mode { anchored, substring, noninc, incremental };

//------------------------------------------------------------------------------
class history_list : public singleton<history_list>
{
public:
    static constexpr int32      c_max_capacity = 999999;

                                history_list() = default;
                                ~history_list() = default;

    // List management.  When the list is at capacity, adding an entry drops
    // the oldest entries to make room; out_dropped receives the number of
    // entries dropped.  Lowering the capacity takes effect at the next add.
    void                        clear();
    bool                        add_history(const char* line, const char* timestamp=nullptr, int32* out_dropped=nullptr);
    bool                        remove_history(int32 index);
    history_list_transaction    start_transaction();    // A minor optimization.
    int32                       get_capacity() const { return m_capacity; }
    void                        set_capacity(int32 capacity);

    // The logical number of the first entry.  It increases as old entries are
    // dropped, and resets when the list is cleared.
    int32                       get_base() const { return 1 + m_dropped; }

    // Cursoring.
    void                        reset_cursor();
    int32                       length() const { return int32(m_entries.size()); }
    int32                       get_index() const { return m_index; }
    bool                        set_index(int32 index);
    const hist_entry*           get_entry(int32 index) const;
    const char*                 get_line(int32 index) const;

    // The list generation changes whenever entries are added, removed, or
    // cleared, invalidating any pointers into the entries.  The search
    // generation changes only when the list is cleared, invalidating any
    // search state.
    uint32                      get_list_generation() const { return m_list_generation; }
    uint32                      get_search_generation() const { return m_search_generation; }

    // Saved entry.
    void                        clear_saved_entry();
    bool                        save_entry(const char* line);
    const hist_entry*           get_saved_entry() const;

    // Range loops.
    auto                        begin() const noexcept { return m_entries.cbegin(); }
    auto                        end() const noexcept { return m_entries.cend(); }
    auto                        cbegin() const noexcept { return m_entries.cbegin(); }
    auto                        cend() const noexcept { return m_entries.cend(); }

private:
    static uint32               next_generation();

    int32                       m_index = 0;
    history_entries             m_entries;
    int32                       m_capacity = c_max_capacity;
    int32                       m_dropped = 0;
    uint32                      m_list_generation = 0;
    uint32                      m_search_generation = 0;

    std::unique_ptr<hist_entry> m_saved;

    int32                       m_in_transaction = 0;
};

//------------------------------------------------------------------------------
class history_list_transaction
{
public:
                                history_list_transaction(int32& in_xact) : m_in_xact(in_xact) { ++m_in_xact; }
                                ~history_list_transaction() { --m_in_xact; }
private:
    int32&                      m_in_xact;
};

//------------------------------------------------------------------------------
// Searches a history_list.  Comparisons use the caller's str_compare_scope.
// Search state is discarded when the list is cleared, and the last found line
// is discarded when the list's entries change.
class history_searcher
{
public:
                                history_searcher() = default;
                                ~history_searcher() = default;

    void                        clear();

    // Anchored and substring searches use the prefix ending at caret; other
    // modes use the whole needle.  nullptr retains the previous needle.
    // start_new initializes the effective caret; false retains it when
    // continuing a search in the same mode, even with an empty needle.
    void                        init(const history_list& list, const char* line, int32 caret, history_search_mode mode, bool start_new=true);
    bool                        has_search_string() const;
    int32                       get_search_len() const { return int32(m_needle.length()); }

    // Incremental searches re-search the starting entry.  next skips the
    // current occurrence; otherwise include the effective caret.  An empty
    // incremental needle matches at the effective caret without advancing.
    int32                       search(const history_list& list, int32 start, int32 direction, int32& begin_pos, int32& end_pos, bool next=false);

private:
    void                        sync(const history_list& list);

    str_moveable                m_needle;
    history_search_mode         m_mode = history_search_mode::anchored;
    int32                       m_caret = 0;
    uint32                      m_list_generation = 0;
    uint32                      m_search_generation = 0;
    const char*                 m_last_found = nullptr; // Borrowed from a history_list.
};

//------------------------------------------------------------------------------
void clear_history();
void replace_from_history(int32 history_index);
extern "C" int get_history_base();
extern "C" int get_history_length();
extern "C" int get_history_offset();
extern "C" void set_history_offset(int32 history_index);
extern "C" const char* get_history_line(int32 history_index);
extern "C" int search_history_for_expansion(const char* string, int anchored);
