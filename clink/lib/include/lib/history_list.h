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

namespace tib {
struct undo_history;
}

//------------------------------------------------------------------------------
// Each caller of history_list::get_line() says what the text is for.  The
// order matters; see g_history_original_text.
enum class history_text
{
    navigation,     // History searches and the history popup.
    general,        // Everything else that shows or uses history text.
    original,       // Always the original text, regardless of edits.
};

// Selects which uses see the original text of a history entry that has been
// edited during the current input line:  this use and every use after it in
// the history_text enum see the original text, and earlier uses see the
// edited text.
//  - history_text::original:   the edited text everywhere (the default).
//  - history_text::general:    the edited text for navigation, and the
//                              original text everywhere else.
//  - history_text::navigation: the original text everywhere.
extern history_text g_history_original_text;

//------------------------------------------------------------------------------
struct hist_entry
{
                                hist_entry();
                                ~hist_entry();
    auto_free_str               m_line;         // The original text.
    auto_free_str               m_timestamp;
    std::unique_ptr<tib::undo_history> m_undo;  // Edits, only while the entry is modified.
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
    const char*                 get_line(int32 index, history_text use) const;
    const char*                 get_line(const hist_entry& entry, history_text use) const;

    // Editing.  The input line edits one slot at a time:  the new input line
    // (the end of history), or a history entry.  Each slot keeps its own undo
    // history; navigate_to() swaps the undo histories as it moves between
    // slots.  The live slot is tracked separately from the cursor, since the
    // cursor can be moved without loading a different entry.
    void                        navigate_to(int32 index);
    void                        navigate_to_empty_new_line();
    int32                       get_live_index() const; // length() for the new input line, or -1 if the live entry was removed.
    bool                        is_modified(int32 index) const;
    bool                        is_live_modified() const;
    void                        end_edit();

    // The list generation changes whenever entries are added, removed, or
    // cleared, invalidating any pointers into the entries.  The search
    // generation changes only when the list is cleared, invalidating any
    // search state.
    uint32                      get_list_generation() const { return m_list_generation; }
    uint32                      get_search_generation() const { return m_search_generation; }

    // Saved entry (the new input line, while navigated away from it).
    void                        clear_saved_entry();
    bool                        save_entry(const char* line);
    bool                        save_entry(std::unique_ptr<hist_entry> saved);
    const hist_entry*           get_saved_entry() const;
    std::unique_ptr<hist_entry> take_saved_entry();

    // Range loops.
    auto                        begin() const noexcept { return m_entries.cbegin(); }
    auto                        end() const noexcept { return m_entries.cend(); }
    auto                        cbegin() const noexcept { return m_entries.cbegin(); }
    auto                        cend() const noexcept { return m_entries.cend(); }

private:
    static uint32               next_generation();
    void                        detach_live_entry(const hist_entry* entry);

    enum class live_slot { new_line, entry, detached };

    int32                       m_index = 0;
    live_slot                   m_live = live_slot::new_line;
    hist_entry*                 m_live_entry = nullptr; // Borrowed; only when m_live is live_slot::entry.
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
                                history_searcher(history_text use=history_text::navigation) : m_use(use) {}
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

    const history_text          m_use;
    str_moveable                m_needle;
    history_search_mode         m_mode = history_search_mode::anchored;
    int32                       m_caret = 0;
    uint32                      m_list_generation = 0;
    uint32                      m_search_generation = 0;
    str_moveable                m_last_found;
    bool                        m_has_last_found = false;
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
