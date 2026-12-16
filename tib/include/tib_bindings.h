// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

// vim: set et ts=4 sw=4 cino={0s:

#pragma once

#include "tib_base.h"

#include <memory>
#include <vector>
#include <assert.h>

namespace tib {

class editor_context;
class binding_prober;
class binding_resolver;
class dispatcher_target;
class binding_handle;
struct resolved_binding;

enum class binding_type : uint8_t
{
    none,
    func,
    macro,
};

class key_table;

typedef std::vector<cstring> binding_params;

class binding_target
{
    friend key_table;

public:
                        ~binding_target() noexcept = default;
                        binding_target() = default;
                        binding_target(binding_type type, const char* text, size_t len=c_auto_length) noexcept;
                        binding_target(const binding_target& t) noexcept = default;
                        binding_target(binding_target&& t) noexcept = default;
                        operator bool() const { return m_type != binding_type::none; }
    binding_target&     operator=(const binding_target& t) noexcept = default;
    binding_target&     operator=(binding_target&& t) noexcept = default;
    bool                operator==(const binding_target& t) const noexcept;
    bool                is_func_name(const char* name) const noexcept;

    binding_type        get_type() const noexcept { return m_type; }
    const char*         get_text() const noexcept { return m_text.c_str(); }
    size_t              get_length() const noexcept { assert(m_type == binding_type::macro); return m_text.length(); }

    void                clear() noexcept;
    void                set_func(const char* name) noexcept;
    void                set_macro(const char* text, size_t len=c_auto_length) noexcept;

protected:
    binding_type        m_type = binding_type::none;
    cstring             m_text;
};

binding_target binding_target_func(const char* name);
binding_target binding_target_macro(const char* text, size_t len=c_auto_length);

struct key_binding
{
                        // No explicit dtor, otherwise it defeats r-value move.
                        //~key_binding() = default;

    cstring             sequence;
    binding_target      target;
    bool                pattern = false;

    // Syntax for pattern bindings is:
    //
    //  %%              Matches literal '%' character.
    //  %#              Matches one or more digits, which are captured into
    //                  the params member of resolved_binding.
    //  %!              Matches one default-encoded mouse byte.  Bytes in the
    //                  range 0x20..0xff are decoded by subtracting 0x20; NUL
    //                  is decoded as zero.  The resulting value is captured
    //                  into the params member of resolved_binding.
    //  %s              Matches one complete self-insertable UTF8 codepoint.
    //  %b              Matches any single byte, including NUL.
    //  anything else   Matches itself.
    //
    // %s and %b must be the entire pattern and do not capture parameters.
    // Their matched bytes are available in resolved_binding::sequence.
    // add() rejects combinations containing either operator.
    // Within a table, resolving key bindings gives precedence to literal
    // bindings, and pattern bindings are considered last.  Across tables,
    // equal-length matches follow table priority; longer matches win.
};

class key_table : public std::enable_shared_from_this<key_table>
{
    friend class binding_prober;

public:
                        ~key_table();
                        key_table() = default;

    // TODO-FUTURE: Need some way to troubleshoot messed up bindings.
    bool                add(key_binding&& binding);
    bool                add(const char* sequence, const binding_target& target, bool pattern=false);
    bool                add(const char* sequence, size_t len, const binding_target& target, bool pattern=false);
    bool                remove(const cstring& sequence, bool pattern=false);
    void                clear();

    // save_baseline() remembers a copy of the current bindings.
    // restore_baseline() replaces the current bindings with that copy, and
    // returns false (changing nothing) if no baseline has been saved.  This
    // lets a host build a table once and then cheaply discard later changes,
    // instead of rebuilding the table.  clear() does not affect the baseline.
    void                save_baseline();
    bool                restore_baseline();
    bool                has_baseline() const noexcept { return m_has_baseline; }

    auto                begin() const noexcept { return m_bindings.cbegin(); }
    auto                end() const noexcept { return m_bindings.cend(); }
    auto                cbegin() const noexcept { return m_bindings.cbegin(); }
    auto                cend() const noexcept { return m_bindings.cend(); }

private:
    static int          sort_predicate(const key_binding& candidate, const key_binding& binding);

private:
    std::vector<key_binding> m_bindings;
    std::vector<key_binding> m_baseline;
    bool                m_has_baseline = false;
};

// A supplier owns this list and may change its tables while it is registered.
// Later tables have priority over earlier tables within the list.
// Tables are read-only through the list; owners may retain mutable pointers.
class key_table_list : public std::vector<std::shared_ptr<const key_table>>, public std::enable_shared_from_this<key_table_list>
{
};

enum class binding_policy : uint8_t
{
    overlay,            // Search this group together with groups below it.
    fallback,           // Search below only when this group misses.
    exclusive,          // Do not search below this group, even on a miss.
};

// Registrations remain active until explicitly removed or the target dies.
// Copies identify the same registration.  A handle owns neither its target
// nor its tables; destroying a handle does not remove its bindings.
class binding_handle
{
public:
                        binding_handle() = default;
                        operator bool() const noexcept;
    bool                operator==(const binding_handle& other) const noexcept;
    bool                operator!=(const binding_handle& other) const noexcept { return !(*this == other); }
    std::shared_ptr<dispatcher_target> get_target() const noexcept;
    void                remove() noexcept;
    // A suspended registration keeps its place in the binding stack, but
    // resolution skips it, including its policy, until it is resumed.
    void                set_suspended(bool suspend) const noexcept;
    bool                is_suspended() const noexcept;

private:
    friend class dispatcher_target;
                        binding_handle(std::weak_ptr<dispatcher_target> target, uint64_t id) noexcept : m_target(std::move(target)), m_id(id) {}

    std::weak_ptr<dispatcher_target> m_target;
    uint64_t            m_id = 0;
};

// A group of key binding tables registered with a policy that controls when
// to fall back to other binding groups in the binding stack.
struct binding_group
{
    std::shared_ptr<const key_table_list> tables;
    binding_policy      policy;
    binding_handle      handle;
    bool                suspended = false;
};

typedef std::vector<binding_group> binding_stack;

enum class dispatch_outcome
{
    miss,               // Input sequence did not resolve to a binding.
    more,               // Input sequence is a prefix of one or more bindings.
    match,              // Input sequence resolved to a binding.
    expired,            // The dispatcher_target weak reference was expired.
};

class dispatcher_target : public std::enable_shared_from_this<dispatcher_target>
{
public:
    virtual             ~dispatcher_target() = default;
                        dispatcher_target() = default;
                        dispatcher_target(const dispatcher_target&) = delete;
    dispatcher_target&  operator=(const dispatcher_target&) = delete;

    // Each registration is an explicit group with one policy.  A supplied
    // list is retained as-is; the single-table overload creates a new list.
    // Suppliers may edit their lists without re-registering them.  Retain
    // the returned handle if needed for inspection or explicit removal.
    // get_bindings() exposes a copy of the binding stack for inspection.
    const binding_stack& get_bindings() const noexcept { return m_bindings; }
    void                clear_all_bindings();
    binding_handle      add_bindings(std::shared_ptr<const key_table> table, binding_policy policy=binding_policy::overlay);
    binding_handle      add_bindings(std::shared_ptr<const key_table_list> tables, binding_policy policy=binding_policy::overlay);
    int32_t             push_macro_text(const char* macro, size_t len);

    // Dispatch an ordinary resolved binding.  A negative return value means
    // the sequence was not handled and permits another handler to process it.
    virtual int32_t     dispatch(const cstring& sequence, int32_t key, const binding_target* binding, const resolved_binding* resolved) noexcept = 0;

    // Called only at dispatch, for each crossed boundary still registered, in
    // the order crossed.  The handle identifies the original registration,
    // even if the host discarded all its copies.
    virtual void        on_binding_fallback(const binding_handle& handle_crossed) noexcept {}

    // Called to report error messages; the dispatcher_target gets to choose
    // how/whether to present them to a user.
    virtual void        report_error(const char* msg) noexcept {}

protected:
    // Called after a group is detached; contextual owners may clean up the
    // other resources associated with that registration.
    virtual void        on_bindings_removed(const binding_handle& handle) noexcept {}

private:
    friend class binding_handle;
    bool                has_bindings(const binding_handle& handle) const noexcept;
    void                remove_bindings(const binding_handle& handle) noexcept;
    binding_group*      find_bindings(const binding_handle& handle) noexcept;

private:
    binding_stack       m_bindings;
    uint64_t            m_next_binding_id = 0;
};

// Keyboard macro recording for an input stream, independently of its targets.
class macro_recorder
{
public:
                        macro_recorder() = default;
                        macro_recorder(const macro_recorder&) = delete;
    macro_recorder&     operator=(const macro_recorder&) = delete;

    // An optional target receives playback error messages.
    int32_t             start_kbd_macro(bool append, dispatcher_target* target=nullptr); // Returns -1 on overflow.
    bool                end_kbd_macro();
    int32_t             play_last_kbd_macro(int32_t count=1, dispatcher_target* target=nullptr); // Returns -1 on overflow.
    void                clear_kbd_macro();

    bool                is_recording_kbd_macro() const { return m_recording_macro; }
    bool                has_last_kbd_macro() const { return m_has_last_macro; }
    const cstring&      get_last_kbd_macro() const { return m_last_macro; } // Can contain NUL chars.

    bool                discard_last_recorded_keyseq();
    bool                record_kbd_macro_input(const char* input, size_t len);

private:
    friend struct resolved_binding;
    friend class binding_prober;
    cstring             m_recording;
    cstring             m_last_macro;
    bool                m_recording_macro = false;
    bool                m_has_last_macro = false;
    size_t              m_discardable_offset = 0;
    uint8_t             m_discardable_length = 0; // Zero means no tracked keyseq.
    bool                m_resolver_alive = true;
};

typedef std::vector<std::weak_ptr<dispatcher_target>> binding_registrants;

struct resolved_binding
{
                        resolved_binding() = default;
                        resolved_binding(std::weak_ptr<macro_recorder> recorder);
                        operator bool();
    bool                more() const { return outcome == dispatch_outcome::more; }
                        // True when the pending sequence contains a complete
                        // fallback and remains a prefix of a longer binding.
    bool                ambiguous() const { return more() && m_ambiguous; }
    bool                is_func_name(const char* name) const;
                        // True when a %s or %b pattern matched.
    bool                is_input_unit() const { return m_input_unit; }
    bool                has_binding_fallback() const { return !m_fallbacks.empty(); }
    bool                dispatch();

    std::shared_ptr<macro_recorder> get_macro_recorder() const;
    std::shared_ptr<macro_recorder> get_macro_recorder_if_recording() const;

    cstring             sequence;
    int32_t             key = 0;
    binding_target      binding_target;
    std::weak_ptr<dispatcher_target> dispatcher_target;
    dispatch_outcome    outcome = dispatch_outcome::miss;
    binding_params      params;

private:
    friend class binding_prober;
    // FUTURE:  I don't think the macro_recorder belongs here; it seems like a
    // better place would be on editor_context.  However, it serves a purpose
    // here -- the binding_resolver owns the macro_recorder, so expiration
    // means the binding_resolver that produced this resolved_binding is gone,
    // and dispatch should fail.
    std::weak_ptr<macro_recorder> m_recorder;
    std::weak_ptr<binding_registrants> m_registrants;
    cstring             m_replay;
    bool                m_ambiguous = false;
    bool                m_input_unit = false;
    std::vector<binding_handle> m_fallbacks;
};

// A binding_prober resolves bytes into key bindings without side effects:
// its resolved_binding results cannot be dispatched, and it never pushes
// surplus input back into the terminal input queue.  Use it to examine bytes
// without consuming them as input.
class binding_prober
{
public:
                        ~binding_prober();
                        binding_prober();
    explicit            binding_prober(bool bottom_group_only);
                        // Share the bindings of another prober or resolver,
                        // or of the resolver that produced a resolved_binding.
                        binding_prober(const binding_prober* prober);
                        binding_prober(const resolved_binding* resolved);
                        binding_prober(const binding_prober&) = delete;
    binding_prober&     operator=(const binding_prober&) = delete;

    void                clear_targets();
    void                add_target(std::weak_ptr<dispatcher_target> target);

    void                reset();
    resolved_binding    step(uint8_t c);
                        // Commit the longest complete binding in the pending
                        // sequence, normally after an ambiguity timeout.
    resolved_binding    resolve_pending();
    bool                pending() const { return !m_sequence.empty(); }

                        // Test pending input plus the supplied bytes against
                        // current bindings.  True for a binding or prefix of
                        // a binding.  Does not dispatch or change pending
                        // input or active binding modes.
    bool                is_keyseq_recognized(const char* sequence, size_t len) const;

protected:
                        binding_prober(binding_prober&&) = default;
    binding_prober&     operator=(binding_prober&& other) noexcept;

    // Null in a binding_prober.  A binding_resolver owns a macro_recorder,
    // which makes its results dispatchable and makes it push surplus input
    // back into the terminal input queue.
    std::shared_ptr<macro_recorder> m_recorder;

private:
    resolved_binding    resolve(bool force);

    std::shared_ptr<binding_registrants> m_registrants;
    bool                m_borrowed_registrants = false;
    bool                m_bottom_group_only = false;
    cstring             m_sequence;
    std::vector<binding_handle> m_fallbacks;
};

// A binding_resolver resolves the terminal input stream into key bindings.
// Its resolved_binding results can be dispatched, it owns the macro_recorder
// for the input stream, and resolution pushes any surplus input after a
// matched binding back into the terminal input queue.
class binding_resolver : public binding_prober
{
public:
                        binding_resolver();
                        binding_resolver(binding_resolver&&) = default;
    binding_resolver&   operator=(binding_resolver&&) = default;

    std::shared_ptr<macro_recorder> get_macro_recorder() const;
    std::shared_ptr<macro_recorder> get_macro_recorder_if_recording() const;
    bool                is_recording_kbd_macro() const;
};

bool is_self_insertable(char c);
bool is_self_insertable(int32_t key);

} // namespace tib
