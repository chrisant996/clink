// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

// vim: set et ts=4 sw=4 cino={0s:

#include "pch.h"
#include "maybe_windows.h"
#include "tib_base.h"
#include "tib_bindings.h"
#include "tib_context.h"
#include "tib_terminal.h"
#include "tib_private.h"
#include <algorithm>
#include <assert.h>

namespace tib {

struct binding_resolver_state
{
    std::weak_ptr<dispatcher_target> quoted_insert_target;
    std::shared_ptr<macro_recorder> recorder;
};

enum class binding_match
{
    none,
    prefix,
    complete,
};

static binding_match match_self_insert_codepoint(const char* input, size_t input_length, size_t& length)
{
    assert(input_length > 0);
    const uint8_t lead = uint8_t(input[0]);
    if (lead >= ' ' && lead < 0x80)
        length = 1;
    else if (lead == 0xc0 || (lead >= 0xc2 && lead <= 0xdf))
        length = 2;
    else if (lead >= 0xe0 && lead <= 0xef)
        length = 3;
    else if (lead >= 0xf0 && lead <= 0xf4)
        length = 4;
    else
        return binding_match::none;

    for (size_t i = 1; i < min(length, input_length); ++i)
    {
        const uint8_t c = uint8_t(input[i]);
        if ((c & 0xc0) != 0x80)
            return binding_match::none;
        if (i == 1 &&
            ((lead == 0xc0 && c != 0x80) ||
             (lead == 0xe0 && c < 0xa0) ||
             (lead == 0xed && c >= 0xa0) ||
             (lead == 0xf0 && c < 0x90) ||
             (lead == 0xf4 && c >= 0x90)))
            return binding_match::none;
    }

    return input_length < length ? binding_match::prefix : binding_match::complete;
}

struct pattern_match
{
    binding_match       match = binding_match::none;
    size_t              length = 0;
    binding_params      params;
};

static pattern_match match_pattern(const key_binding* pattern, const char* input, size_t input_length)
{
    const char* const sequence = pattern->sequence.c_str();
    const size_t sequence_length = pattern->sequence.length();
    size_t input_pos = 0;
    size_t sequence_pos = 0;
    pattern_match result;

    while (input_pos < input_length && sequence_pos < sequence_length)
    {
        if (sequence[sequence_pos] == '%')
        {
            if (sequence_pos + 1 >= sequence_length)
            {
                assert(false && "malformed binding pattern");
                return result;
            }

            const char op = sequence[sequence_pos + 1];
            switch (op)
            {
            case '#':
                // Match 1 or more digits.
                if (input[input_pos] >= '0' && input[input_pos] <= '9')
                {
                    const size_t param_begin = input_pos;
                    do
                    {
                        ++input_pos;
                    } while (input_pos < input_length && input[input_pos] >= '0' && input[input_pos] <= '9');
                    result.params.emplace_back(input + param_begin, input_pos - param_begin);
                    sequence_pos += 2;
                    continue;
                }
                // Not a digit; pattern does not match.
                return result;

            case '!':
                // Match 1 character in the range 0x20..0xff or 0x00.
                // If >= 0x20 then subtract 0x20 and convert it to a numeric
                // string.  If 0x00 then convert 0 to a numeric string.  This
                // lets consumers of tib support the default mouse encoding
                // without needing to parse the raw bytes themselves.
                if (!input[input_pos] || uint8_t(input[input_pos]) >= 0x20)
                {
                    cstring param;
                    const uint8_t value = uint8_t(input[input_pos]);
                    if (value >= 0x20)
                        param.printf("%u", value - 0x20);
                    result.params.emplace_back(std::move(param));
                    sequence_pos += 2;
                    ++input_pos;
                    continue;
                }
                return result;

            case '%':
            default:
                ++sequence_pos;
                break;
            }
        }

        if (input[input_pos] != sequence[sequence_pos])
            return result;
        ++input_pos;
        ++sequence_pos;
    }

    if (sequence_pos == sequence_length)
    {
        // If the pattern sequence has been consumed then it might only be a
        // prefix of the full input.  A prefix is a shadow fallback, and the
        // input_pos separates it from the surplus input that must be
        // replayed.
        result.match = binding_match::complete;
        result.length = input_pos;
    }
    else if (input_pos == input_length)
    {
        // If the input has been exhausted before the pattern is complete,
        // then more input could still match.
        result.match = binding_match::prefix;
    }
    return result;
}



binding_target::binding_target(binding_type type, const char* text, size_t len) noexcept
{
    switch (type)
    {
    case binding_type::none:
        assert(m_type == binding_type::none);
        assert(m_text.empty());
        break;
    case binding_type::func:
        set_func(text);
        break;
    case binding_type::macro:
        set_macro(text, len);
        break;
    case binding_type::quoted_insert:
        assert(len == 1);
        assert(*text);
        set_quoted_insert(*text);
        break;
    case binding_type::lowercase_version:
        assert(!text);
        assert(!len);
        set_lowercase_version();
        break;
    default:
        assert(false);
        break;
    }
}

binding_target binding_target_func(const char* name)
{
    return binding_target(binding_type::func, name);
}

binding_target binding_target_macro(const char* text, size_t len)
{
    return binding_target(binding_type::macro, text, len);
}

binding_target binding_target_quoted_insert(char c)
{
    return binding_target(binding_type::quoted_insert, &c, 1);
}

binding_target binding_target_lowercase_version()
{
    return binding_target(binding_type::lowercase_version, nullptr, 0);
}

bool binding_target::operator==(const binding_target& t) const noexcept
{
    if (m_type != t.m_type)
        return false;
    switch (m_type)
    {
    case binding_type::none:
    case binding_type::lowercase_version:
        break;
    case binding_type::func:
        if (_stricmp(m_text.c_str(), t.m_text.c_str()) != 0)
            return false;
        break;
    case binding_type::macro:
        if (m_text.length() != t.m_text.length())
            return false;
        if (memcmp(m_text.c_str(), t.m_text.c_str(), m_text.length()) != 0)
            return false;
        break;
    default:
        assert(false);
        break;
    }
    return true;
}

bool binding_target::is_func_name(const char* name) const noexcept
{
    return (name && m_type == binding_type::func && _stricmp(name, m_text.c_str()) == 0);
}

void binding_target::clear() noexcept
{
    m_type = binding_type::none;
    m_text = nullptr;
}

void binding_target::set_func(const char* name) noexcept
{
    assert(name);
    m_type = binding_type::func;
    m_text = name;
}

void binding_target::set_macro(const char* text, size_t len) noexcept
{
    assert(text);
    m_type = binding_type::macro;
    m_text.set(text, len);
}

void binding_target::set_quoted_insert(char c) noexcept
{
    assert(c);
    m_type = binding_type::quoted_insert;
    m_text.append_char(c);
}

void binding_target::set_lowercase_version() noexcept
{
    m_type = binding_type::lowercase_version;
}



key_table::~key_table()
{
}

int key_table::sort_predicate(const key_binding& candidate, const key_binding& binding)
{
    // Sort order is:
    //  1.  Literal bindings, in alphabetical order.
    //  2.  Pattern bindings, in alphabetical order.
    int comparison = int(candidate.pattern) - int(binding.pattern);
    if (!comparison)
    {
        const size_t common_length = min(candidate.sequence.length(), binding.sequence.length());
        comparison = memcmp(candidate.sequence.c_str(), binding.sequence.c_str(), common_length);
        if (!comparison)
            comparison = int(candidate.sequence.length()) - int(binding.sequence.length());
    }
    return comparison < 0;
}

bool key_table::add(key_binding&& binding)
{
    assert(binding.sequence.length() > 0);
    if (!binding.sequence.length())
        return false;

    if (binding.target.get_type() == binding_type::lowercase_version)
    {
        const char last = binding.sequence.c_str()[binding.sequence.length() - 1];
        assert(!binding.pattern && last >= 'A' && last <= 'Z');
        if (binding.pattern || last < 'A' || last > 'Z')
            return false;
    }

    const auto found = std::lower_bound(m_bindings.begin(), m_bindings.end(), binding, sort_predicate);

    if (found != m_bindings.end() && found->sequence == binding.sequence)
        *found = std::move(binding);
    else
        m_bindings.insert(found, std::move(binding));

    return true;
}

bool key_table::add(const char* sequence, const binding_target& target, bool pattern)
{
    key_binding binding;
    binding.sequence = sequence;
    binding.target = target;
    binding.pattern = pattern;
    return add(std::move(binding));
}

bool key_table::add(const char* sequence, size_t len, const binding_target& target, bool pattern)
{
    key_binding binding;
    binding.sequence.set(sequence, len);
    binding.target = target;
    binding.pattern = pattern;
    return add(std::move(binding));
}

bool key_table::remove(const cstring& sequence, bool pattern)
{
    assert(sequence.length() > 0);
    if (!sequence.length())
        return false;

    key_binding binding;
    binding.sequence = sequence;
    binding.pattern = pattern;

    const auto found = std::lower_bound(m_bindings.begin(), m_bindings.end(), binding, sort_predicate);

    if (found != m_bindings.end() && found->sequence == sequence)
        m_bindings.erase(found);

    return true;
}

void key_table::clear()
{
    m_bindings.clear();
}



binding_handle::operator bool() const noexcept
{
    return bool(get_target());
}

bool binding_handle::operator==(const binding_handle& other) const noexcept
{
    return (m_id == other.m_id &&
            !m_target.owner_before(other.m_target) &&
            !other.m_target.owner_before(m_target));
}

std::shared_ptr<dispatcher_target> binding_handle::get_target() const noexcept
{
    auto target = m_target.lock();
    if (!target || !target->has_bindings(*this))
        return nullptr;
    return target;
}

void binding_handle::remove() noexcept
{
    if (auto target = m_target.lock())
        target->remove_bindings(*this);
    m_target.reset();
    m_id = 0;
}



bool dispatcher_target::has_bindings(const binding_handle& handle) const noexcept
{
    return std::any_of(m_bindings.begin(), m_bindings.end(),
        [&](const binding_group& group) { return group.handle == handle; });
}

void dispatcher_target::remove_bindings(const binding_handle& handle) noexcept
{
    auto found = std::find_if(m_bindings.begin(), m_bindings.end(),
        [&](const binding_group& group) { return group.handle == handle; });
    if (found != m_bindings.end())
        m_bindings.erase(found);
}

void dispatcher_target::clear_all_bindings()
{
    m_bindings.clear();
}

binding_handle dispatcher_target::add_bindings(std::shared_ptr<const key_table> table, binding_policy policy)
{
    assert(table);
    auto tables = std::make_shared<key_table_list>();
    tables->push_back(std::move(table));
    return add_bindings(std::move(tables), policy);
}

binding_handle dispatcher_target::add_bindings(std::shared_ptr<const key_table_list> tables, binding_policy policy)
{
    assert(tables);
    auto id = ++m_next_binding_id;
    if (!id) // Reserve 0 as an invalid ID.
        id = ++m_next_binding_id;
    const binding_handle handle(shared_from_this(), id);
    m_bindings.push_back({ std::move(tables), policy, handle });
    return handle;
}

int32_t dispatcher_target::push_macro_text(const char* macro, size_t len)
{
    const auto pushed = term_push_playback(true/*is_macro*/, macro, len);
    if (pushed < 0)
    {
        cstring msg;
        msg.printf("Maximum macro execution depth exceeded (%d).", c_max_playback_depth);
        report_error(msg.c_str());
    }
    return pushed;
}



int32_t macro_recorder::start_kbd_macro(bool append, tib::dispatcher_target* target)
{
    if (m_recording_macro)
        return false;

    assert(m_recording.empty());

    if (append)
    {
        const auto pushed = play_last_kbd_macro(1, target);
        if (pushed < 0)
            return pushed;
    }

    m_recording_macro = true;
    m_discardable_length = 0;
    return true;
}

bool macro_recorder::end_kbd_macro()
{
    if (!m_recording_macro)
        return false;

    m_discardable_length = 0;
    m_recording_macro = false;
    m_last_macro = m_recording;
    m_has_last_macro = true;
    m_recording.clear();
    return true;
}

int32_t macro_recorder::play_last_kbd_macro(int32_t count, tib::dispatcher_target* target)
{
    if (m_recording_macro || !m_has_last_macro)
        return false;

    if (!m_last_macro.empty())
    {
        while (count-- > 0)
        {
            int32_t pushed;
            if (target)
                pushed = target->push_macro_text(m_last_macro.c_str(), m_last_macro.length());
            else
                pushed = term_push_playback(true/*is_macro*/, m_last_macro.c_str(), m_last_macro.length());
            if (pushed <= 0)
                return pushed;
        }
    }
    return true;
}

bool macro_recorder::discard_last_recorded_keyseq()
{
    assert(m_recording_macro);
    if (!m_recording_macro || !m_discardable_length)
        return false;

    const auto discard_len = m_discardable_length;
    m_discardable_length = 0;
    assert(m_discardable_offset + discard_len <= m_recording.length());
    if (m_discardable_offset + discard_len != m_recording.length())
        return false;

    m_recording.set_length(m_discardable_offset);
    return true;
}

bool macro_recorder::record_kbd_macro_input(const char* input, size_t len)
{
    assert(m_recording_macro);
    if (!m_recording_macro)
        return false;

    m_discardable_offset = m_recording.length();
    m_discardable_length = 0;

    if (m_recording.append(input, len))
        return true;

    m_recording_macro = false;
    m_recording.clear();
    return false;
}

void macro_recorder::clear_kbd_macro()
{
    m_discardable_length = 0;
    m_recording_macro = false;
    m_recording.clear();
    m_last_macro.clear();
    m_has_last_macro = false;
}



resolved_binding::resolved_binding(std::weak_ptr<binding_resolver_state> state)
: m_resolver_state(state)
{
}

resolved_binding::operator bool()
{
    return (outcome == dispatch_outcome::match ||
            outcome == dispatch_outcome::self_insert ||
            outcome == dispatch_outcome::quoted_insert);
}

bool resolved_binding::is_func_name(const char* name) const
{
    return (outcome == dispatch_outcome::match &&
            binding_target.is_func_name(name));
}

bool resolved_binding::dispatch()
{
    if (more())
        return false;

    auto state = m_resolver_state.lock();
    if (!state)
        return false;

    // Resolution defers fallback switches until dispatch, since dispatch
    // might not happen at all (e.g. when probing with is_keyseq_recognized).
    // Finalize any deferred switches at the beginning of a dispatch.
    auto fallbacks = std::move(m_fallbacks);
    m_fallbacks.clear();
    for (const auto& handle : fallbacks)
    {
        // Handles own neither the tables nor the target.  Removing a group
        // cancels its pending notification, even if an earlier callback
        // removes it or the original handle was discarded.
        if (auto target = handle.get_target())
            target->on_binding_fallback(handle);
    }

    const bool self_insert = (outcome == dispatch_outcome::self_insert);
    const bool quoted_insert = (outcome == dispatch_outcome::quoted_insert);
    const bool literal_insert = self_insert || quoted_insert;
    assert(implies(self_insert, is_self_insertable(key)));
    assert(implies(literal_insert, sequence.length() >= 1));
    assert(implies(quoted_insert, sequence.length() == 1));
    assert(implies(literal_insert, uint8_t(sequence.c_str()[0]) == key));

    if (auto recorder = get_macro_recorder_if_recording())
    {
        // Each new dispatch loses the right to discard any earlier recorded
        // key sequences.
        recorder->m_discardable_length = 0;

        const bool record = (outcome == dispatch_outcome::self_insert ||
                             outcome == dispatch_outcome::quoted_insert ||
                             outcome == dispatch_outcome::miss ||
                             (outcome == dispatch_outcome::match && binding_target.get_type() != binding_type::macro));
        if (record)
        {
            if (recorder->record_kbd_macro_input(sequence.c_str(), sequence.length()))
            {
                assert(sequence.length() <= 0xff);
                recorder->m_discardable_length = uint8_t(sequence.length());
            }
            else
            {
                ding();
            }
        }
    }

    switch (outcome)
    {
    case dispatch_outcome::self_insert:
    case dispatch_outcome::quoted_insert:
    case dispatch_outcome::match:
        {
            if (m_replay.length())
            {
                // Anything in m_replay is surplus following the selected
                // shadow fallback.  Push it into the playback queue before
                // dispatching, so any macro text from the fallback runs
                // first, followed by this suffix, then older pending input.
                if (term_push_playback(false/*is_macro*/, m_replay.c_str(), m_replay.length()) <= 0)
                {
                    ding();
                    return false;
                }
            }

            auto ctx = dispatcher_target.lock();
            if (ctx)
            {
                tib::binding_target quoted_target;
                const tib::binding_target* target = &binding_target;
                if (quoted_insert)
                {
                    quoted_target.set_quoted_insert(char(key));
                    target = &quoted_target;
                }

                assert(self_insert == (!target || !*target));
                if (target && target->get_type() == binding_type::macro)
                {
                    ctx->push_macro_text(target->get_text(), target->get_length());
                }
                else
                {
                    const int32_t result = ctx->dispatch(sequence, key, target, this);
                    if (result == c_dispatch_request_quoted_insert)
                        state->quoted_insert_target = ctx;
                }
                return true;
            }
            else
            {
                outcome = dispatch_outcome::expired;
            }
        }
        break;
    case dispatch_outcome::miss:
        ding();
        break;
    case dispatch_outcome::more:
        break;
    default:
        assert(false); // Should be impossible.
        break;
    }

    return false;
}

std::shared_ptr<macro_recorder> resolved_binding::get_macro_recorder() const
{
    auto state = m_resolver_state.lock();
    if (!state)
        return nullptr;
    if (!state->recorder)
        state->recorder = std::make_shared<macro_recorder>();
    return state->recorder;
}

std::shared_ptr<macro_recorder> resolved_binding::get_macro_recorder_if_recording() const
{
    auto state = m_resolver_state.lock();
    if (!state || !state->recorder || !state->recorder->is_recording_kbd_macro())
        return nullptr;
    return state->recorder;
}



binding_resolver::binding_resolver()
    : m_registrants(std::make_shared<binding_registrants>())
    , m_state(std::make_shared<binding_resolver_state>())
{
}

binding_resolver::binding_resolver(const resolved_binding* resolved)
    : m_state(std::make_shared<binding_resolver_state>())
    , m_borrowed_registrants(true)
{
    if (resolved)
        m_registrants = resolved->m_registrants.lock();
    if (!m_registrants)
        m_registrants = std::make_shared<binding_registrants>();
}

binding_resolver::binding_resolver(const binding_resolver* resolver)
    : m_state(std::make_shared<binding_resolver_state>())
    , m_borrowed_registrants(true)
{
    if (resolver)
        m_registrants = resolver->m_registrants;
    if (!m_registrants)
        m_registrants = std::make_shared<binding_registrants>();
}

void binding_resolver::clear_targets()
{
    assert(!m_borrowed_registrants);
    if (!m_borrowed_registrants)
        m_registrants->clear();
    m_state->quoted_insert_target.reset();
    m_fallbacks.clear();
}

void binding_resolver::add_target(std::weak_ptr<dispatcher_target> target)
{
    assert(!m_borrowed_registrants);
    if (!m_borrowed_registrants)
        m_registrants->emplace_back(target);
    reset();
}

void binding_resolver::reset()
{
    m_state->quoted_insert_target.reset();
    m_sequence.clear();
    m_fallbacks.clear();
}

resolved_binding binding_resolver::step(uint8_t c)
{
    if (quoted_insert_pending())
    {
        const std::weak_ptr<dispatcher_target> weak = m_state->quoted_insert_target;
        reset();

        resolved_binding resolved(m_state);
        resolved.sequence.append(reinterpret_cast<const char*>(&c), 1);
        resolved.key = c;
        resolved.dispatcher_target = weak;
        resolved.outcome = dispatch_outcome::quoted_insert;
        resolved.m_registrants = m_registrants;
        resolved.m_resolver_state = m_state;
        return resolved;
    }

    m_sequence.append(reinterpret_cast<const char*>(&c), 1);
    auto resolved = resolve(false);
    resolved.m_registrants = m_registrants;
    resolved.m_resolver_state = m_state;
    return resolved;
}

resolved_binding binding_resolver::resolve_pending()
{
    auto resolved = resolve(true);
    resolved.m_registrants = m_registrants;
    resolved.m_resolver_state = m_state;
    return resolved;
}

bool binding_resolver::quoted_insert_pending() const
{
    return !m_state->quoted_insert_target.expired();
}

std::shared_ptr<macro_recorder> binding_resolver::get_macro_recorder() const
{
    if (!m_state->recorder)
        m_state->recorder = std::make_shared<macro_recorder>();
    return m_state->recorder;
}

std::shared_ptr<macro_recorder> binding_resolver::get_macro_recorder_if_recording() const
{
    if (!m_state->recorder || !m_state->recorder->is_recording_kbd_macro())
        return nullptr;
    return m_state->recorder;
}

bool binding_resolver::is_recording_kbd_macro() const
{
    return (m_state->recorder && m_state->recorder->is_recording_kbd_macro());
}

bool binding_resolver::is_keyseq_recognized(const char* const sequence, const size_t _len) const
{
    assert(_len);
    assert(!quoted_insert_pending());
    if (quoted_insert_pending() || !_len)
        return false;

    // Index the pending and new bytes together, allowing replay across either
    // buffer without allocating a combined string.
    const size_t pending_length = m_sequence.length();
    const size_t len = pending_length + _len;

    // Share the active bindings, starting with no input state.
    binding_resolver probe(this);
    size_t self_insert_bytes = 0;
    size_t consumed = 0;
    while (consumed < len)
    {
        const uint8_t c = ((consumed < pending_length) ?
                           m_sequence.c_str()[consumed] :
                           sequence[consumed - pending_length]);
        ++consumed;

        auto resolved = probe.step(c);

        // Every examined byte must remain in the result or its replay.
        // Recovery that discarded a prefix cannot recognize the sequence.
        if (resolved.sequence.length() + resolved.m_replay.length() != consumed - self_insert_bytes)
            return false;

        if (resolved.more())
        {
            if (consumed != len)
                continue;

            // The input was fully consumed.

            // If no bytes were self-insert yet, the outcome is conclusive;
            // either the full input is a prefix of a binding, or the full
            // input exactly matches a binding.
            if (!self_insert_bytes)
                return true;

            // The remaining suffix has no complete fallback, so not all input
            // can be handled as self-insert, and therefore the input does not
            // represent a bound key sequence.
            if (!resolved.ambiguous())
                return false;

            // Resolve the ambiguous suffix and finish processing it.
            resolved = probe.resolve_pending();
            assert(!resolved.more()); // Impossible without a bug elsewhere.
        }
        else if (resolved.outcome == dispatch_outcome::match)
        {
            // Fallback recovery could result in the resolved sequence being
            // less than len.  Any recovery means not a recognized sequence.
            return resolved.sequence.length() == len;
        }

        // The two valid non-self-insert cases were handled above.  At this
        // point, if it isn't self-insert then it isn't recognized.
        if (resolved.outcome != dispatch_outcome::self_insert)
            return false;

        // Examine any surplus input again after self-insert.
        self_insert_bytes += resolved.sequence.length();
        consumed = self_insert_bytes;
    }

    // Valid non-self-insert cases are handled earlier.  Once the input is
    // fully consumed but isn't a valid non-self-insert case, then the input
    // is only a recognized key sequence if the entire input is self-insert.
    return self_insert_bytes == len;
}

resolved_binding binding_resolver::resolve(bool force)
{
    // step() always appends a byte before resolving, but resolve_pending() is
    // public and may be called when no sequence is pending.  Besides defining
    // that case as a miss, this guard keeps the input[-1] access below safe.
    if (!m_sequence.length())
        return resolved_binding();

    struct step_state
    {
        bool            is_prefix = false;
        int8_t          can_self_insert = -1;

        // Resolution cannot return the first complete match: it must retain
        // enough information to construct a resolved_binding after every
        // table has had a chance to provide a longer match or prefix.  The
        // saved_state below copies this once per group so a fallback retry
        // can discard the missed group's self-insert policy.
        struct candidate
        {
            size_t          length = 0;
            cstring         sequence;
            int32_t         key = 0;
            const binding_target* binding = nullptr;
            std::weak_ptr<dispatcher_target> dispatcher;
            binding_params  params;
            bool            self_insert = false;
        } best;
    };

#ifdef DEBUG
    bool retried_sequence = false;
#endif

retry_sequence:
    const char* const input = m_sequence.c_str();
    const size_t input_length = m_sequence.length();
    const uint8_t c = input[input_length - 1];

    // Centralize selection of the best complete fallback found so far.
    // Longer matches win across tables and dispatcher targets.  At equal
    // length, the first explicit binding retains normal resolver priority;
    // the sole exception lets an explicit binding replace the synthesized
    // self-insert candidate for the same byte.
    const auto consider_best = [](step_state& state,
                                  size_t length,
                                  const char* sequence,
                                  int32_t key,
                                  const binding_target* binding,
                                  const std::weak_ptr<dispatcher_target>& dispatcher,
                                  binding_params&& params,
                                  bool self_insert=false) {
        if (length < state.best.length ||
            (length == state.best.length && (!state.best.self_insert || self_insert)))
            return;

        state.best.length = length;
        state.best.sequence.set(sequence, length);
        state.best.key = key;
        state.best.binding = binding;
        state.best.dispatcher = dispatcher;
        state.best.params = std::move(params);
        state.best.self_insert = self_insert;
    };

    // Search the key tables in priority order (later tables overlay earlier
    // tables) looking for the longest complete match and for any binding that
    // can consume more input.  Equal-length matches retain priority order.
    step_state state;
    for (auto& weak : *m_registrants)
    {
        std::shared_ptr<dispatcher_target> target = weak.lock();
        if (!target)
            continue;

        const auto& groups = target->get_bindings();
        const step_state saved_state = state;
        for (auto group = groups.rbegin(); group != groups.rend(); ++group)
        {
            if (std::find(m_fallbacks.begin(), m_fallbacks.end(), group->handle) != m_fallbacks.end())
                continue;

            const auto& tables = *group->tables;
            for (auto entry = tables.rbegin(); entry != tables.rend(); ++entry)
            {
                const auto& table = *entry;
                assert(table);
                // Only one table can accept self-insert input; the last one in
                // the bindings list from the first dispatcher_target with a
                // self-insert table wins.
                assert(state.can_self_insert <= 0);
                if (state.can_self_insert < 0)
                    state.can_self_insert = table->can_self_insert();

                // Self-insert acts as an implicit binding for the first complete
                // UTF8 codepoint.  An incomplete codepoint remains a prefix, so
                // it cannot be dispatched or timed out as a single byte.
                // The can_self_insert bookkeeping above preserves the rule that
                // the highest-priority table which explicitly sets self-insert
                // policy decides whether this fallback is available.
                if (state.can_self_insert > 0)
                {
                    size_t length = 0;
                    const auto match = match_self_insert_codepoint(input, input_length, length);
                    if (match == binding_match::prefix)
                        state.is_prefix = true;
                    else if (match == binding_match::complete)
                    {
                        binding_params no_params;
                        consider_best(state, length, input, uint8_t(input[0]),
                                      nullptr, weak, std::move(no_params), true);
                    }
                }

                const auto& bindings = table->m_bindings;
                const auto patterns = std::partition_point(bindings.begin(), bindings.end(), [](const key_binding& binding) {
                    return !binding.pattern;
                });
                const auto find_literal = [&](const char* sequence, size_t length) {
                    return std::lower_bound(bindings.begin(), patterns, sequence, [&](const key_binding& candidate, const char* sequence) {
                        const size_t common_length = min(candidate.sequence.length(), length);
                        const int comparison = memcmp(candidate.sequence.c_str(), sequence, common_length);
                        return comparison < 0 || (comparison == 0 && candidate.sequence.length() < length);
                    });
                };

                // Independently determine whether the whole accumulated input is
                // still the prefix of a strictly longer literal binding (versus
                // pattern bindings).  The complete-fallback search below cannot
                // answer that when an exact binding also exists for the current
                // input.
                const auto found = find_literal(input, input_length);
                if (found != patterns &&
                    found->sequence.length() >= input_length &&
                    memcmp(found->sequence.c_str(), input, input_length) == 0)
                {
                    auto longer = found;
                    if (longer->sequence.length() == input_length)
                    {
                        // Skip the exact binding: only a strict extension means
                        // the resolver needs another byte.  Since the literal
                        // bindings are in sorted order, any binding extending it
                        // is immediately next.
                        ++longer;
                    }
                    if (longer != patterns &&
                        longer->sequence.length() > input_length &&
                        memcmp(longer->sequence.c_str(), input, input_length) == 0)
                    {
                        state.is_prefix = true;
                    }
                }

                // Find the longest literal binding in this table that is a prefix
                // of the accumulated input.  It becomes the fallback if a longer
                // binding eventually mismatches or the host resolves a timeout.
                // Stop after the first match in this table, but keep scanning
                // other tables: a globally longer fallback beats table priority,
                // while equal lengths retain the earlier table's priority.
                for (size_t length = input_length; length; --length)
                {
                    // Look for an exact literal binding for input[0..length).
                    // On a miss, continue reaches the loop's --length expression,
                    // which tries the next-shorter prefix.  This visits at most
                    // input_length prefixes; each visit performs one binary
                    // search of the table's sorted literal bindings.
                    auto matched = find_literal(input, length);
                    if (matched == patterns ||
                        matched->sequence.length() != length ||
                        memcmp(matched->sequence.c_str(), input, length) != 0)
                        continue;

                    // A lowercase_version binding must check if the sequence
                    // matches a binding if the last byte in the sequence is
                    // converted to lowercase.
                    cstring matched_sequence(input, length);
                    int32_t matched_key = uint8_t(input[length - 1]);
                    if (matched->target.get_type() == binding_type::lowercase_version)
                    {
                        const char last = input[length - 1];
                        if (last >= 'A' && last <= 'Z')
                        {
                            matched_key = last + ('a' - 'A');
                            matched_sequence.set_at(length - 1, char(matched_key));
                            matched = find_literal(matched_sequence.c_str(), length);
                        }

                        if (matched == patterns ||
                            matched->sequence.length() != length ||
                            memcmp(matched->sequence.c_str(), matched_sequence.c_str(), length) != 0 ||
                            matched->target.get_type() == binding_type::lowercase_version)
                        {
                            // If there's no matching lowercase binding, then
                            // ignore the lowercase_version binding and just
                            // continue searching the key_tables.
                            continue;
                        }
                    }

                    // Offer this complete literal binding to the global fallback
                    // selection.  Its consumed length also identifies any suffix
                    // that must later be replayed.  No shorter literal binding in
                    // this table can win, so the table-local search is finished.
                    binding_params no_params;
                    consider_best(state, length, matched_sequence.c_str(), matched_key,
                                  &matched->target, weak, std::move(no_params));
                    break;
                }

                // Patterns are effectively unsorted, so check every pattern
                // binding.  A complete result may consume only an initial portion
                // of input and is therefore a fallback candidate; a prefix result
                // means at least one pattern can still consume another byte.
                for (auto pattern = patterns; pattern != bindings.end(); ++pattern)
                {
                    pattern_match result = match_pattern(&*pattern, input, input_length);
                    if (result.match == binding_match::complete)
                    {
                        // Preserve the pattern's consumed length and captures in
                        // case it is the longest fallback.  Any unconsumed input
                        // becomes replay text when that fallback is selected.
                        consider_best(state, result.length, input, uint8_t(input[result.length - 1]),
                                      &pattern->target, weak, std::move(result.params));
                    }
                    else if (result.match == binding_match::prefix)
                    {
                        state.is_prefix = true;
                    }
                }

                // Only one table gets to accept self-insert input.
                if (state.can_self_insert > 0)
                    state.can_self_insert = 0;
            }

            // A viable longer binding is not a miss, nor is input for which a
            // complete fallback (including self-insert) has already been
            // found.  The binding_policy determines whether resolution can
            // continue past a fallback boundary.  Record the transition here,
            // but tell the target only if and when the result is dispatched.
            if (group->policy == binding_policy::overlay)
                continue;
            if (!state.is_prefix && !state.best.length && std::next(group) != groups.rend() &&
                group->policy == binding_policy::fallback)
            {
                state = saved_state;
                m_fallbacks.push_back(group->handle);
                continue;
            }
            break;
        }
    }

    // Decide whether to wait only after all tables and targets have
    // contributed their prefix and fallback information.  Ordinarily any
    // viable extension keeps the sequence pending.  resolve_pending() passes
    // force=true so a timeout commits an available fallback; a pure prefix
    // without a fallback must still wait.  Keep m_sequence intact while
    // returning more.
    if (state.is_prefix && !(force && state.best.length))
    {
        resolved_binding resolved;
        resolved.sequence = m_sequence;
        resolved.key = c;
        resolved.outcome = dispatch_outcome::more;
        resolved.m_ambiguous = (state.best.length > 0);
        // Do not reset() yet; there is more...
        return resolved;
    }

    // Reaching here means no longer binding is viable, or the host explicitly
    // resolved an ambiguity.  Materialize the globally longest fallback now;
    // doing this after the prefix decision prevents premature dispatch.  Save
    // everything after the consumed prefix for dispatch() to replay, then
    // reset the resolver for the next logical input sequence.
    if (state.best.length)
    {
        resolved_binding resolved(m_state);
        resolved.sequence = std::move(state.best.sequence);
        resolved.key = state.best.key;
        if (state.best.binding)
            resolved.binding_target = *state.best.binding;
        resolved.dispatcher_target = state.best.dispatcher;
        resolved.params = std::move(state.best.params);
        resolved.outcome = state.best.self_insert ? dispatch_outcome::self_insert : dispatch_outcome::match;
        if (state.best.length < input_length)
            resolved.m_replay.set(input + state.best.length, input_length - state.best.length);
        resolved.m_fallbacks = std::move(m_fallbacks);
        reset();
        return resolved;
    }

    if (m_sequence.length() > 1 && (c & 0xc0) != 0x80)
    {
        // Discard the sequence before c and try again.  Keep any table
        // fallback pending until a result is dispatched.
        m_sequence.clear();
        m_state->quoted_insert_target.reset();
        m_sequence.set(reinterpret_cast<const char*>(&c), 1);
#ifdef DEBUG
        assert(!retried_sequence);
        retried_sequence = true;
#endif
        force = false;
        // This is not a loop: the sequence is now only c and length 1, so the
        // retry can't reach here again.
        goto retry_sequence;
    }

    resolved_binding resolved;
    resolved.sequence = m_sequence;
    resolved.key = c;
    resolved.outcome = dispatch_outcome::miss;
    resolved.m_fallbacks = std::move(m_fallbacks);
    reset();
    return resolved;
}



bool is_self_insertable(char c)
{
    return (c < 0 || c >= ' ');
}

bool is_self_insertable(int32_t key)
{
    return (key >= ' ' && key <= 0xff);
}

} // namespace tib
