// Copyright (c) 2026 Christopher Antos
// License: http://opensource.org/licenses/MIT

// vim: set et ts=4 sw=4 cino={0s:

#include "maybe_windows.h"
#include "test.h"
#include "test_util.h"
#include "tib.h"
#include "tib_private.h"

static std::shared_ptr<tib::key_table_list> make_test_tables(std::initializer_list<std::shared_ptr<const tib::key_table>> tables)
{
    auto list = std::make_shared<tib::key_table_list>();
    list->insert(list->end(), tables.begin(), tables.end());
    return list;
}

struct counted_parameter_request : tib::parameter_request
{
    int calls = 0;
    bool canceled = false;
    void on_end(tib::editor_context& ctx, bool was_canceled) override
    {
        parameter_request::on_end(ctx, was_canceled);
        ++calls;
        canceled = was_canceled;
    }
};

static void initialize_context(tib::editor_context& context, const char* text,
                               tib::textpos_t caret)
{
    context.initialize(text);
    context.set_caret(caret);
}

static void invoke_command(tib::editor_context& context, const char* name)
{
    const auto command = tib::editor_context::lookup_registered_command(name);
    REQUIRE(command != nullptr);
    REQUIRE(command(context, 0, name, nullptr) == 0);
}

static void dispatch_macro_command(tib::editor_context& context, const char* sequence, const char* name)
{
    const tib::binding_target binding = tib::binding_target_func(name);
    REQUIRE(context.dispatch(sequence, 0, &binding, nullptr) == 0);
}

static int32_t accept_test_parameter(tib::editor_context& ctx, int32_t, const char*, const tib::resolved_binding*) noexcept
{
    tib::cstring parameter;
    if (!ctx.accept_read_parameter(parameter))
        return -1;
    ctx.insert_text(parameter.c_str());
    return 0;
}

TEST_CASE("Parameter request command lookup")
{
    static const tib::editor_command commands[] =
    {
        { "parameter-end", tib::end_of_line },
        { "PARAMETER-BEGIN", tib::begin_of_line },
    };
    auto request = std::make_shared<tib::parameter_request>();
    REQUIRE(request->find_command("parameter-end") == nullptr);
    REQUIRE(request->find_command(nullptr) == nullptr);
    REQUIRE(request->find_command("forward-char") == nullptr);

    request->set_commands(commands, 1);
    REQUIRE(request->find_command("PaRaMeTeR-EnD") == tib::end_of_line);
    REQUIRE(request->find_command("parameter-begin") == nullptr);

    request->set_commands(commands);
    REQUIRE(request->find_command("parameter-end") == tib::end_of_line);
    REQUIRE(request->find_command("parameter-begin") == tib::begin_of_line);
    REQUIRE(request->find_command(nullptr) == nullptr);
    REQUIRE(request->find_command("missing-command") == nullptr);
    REQUIRE(request->find_command("parameter") == nullptr);
    REQUIRE(request->find_command("parameter-end-extra") == nullptr);
    REQUIRE(request->find_command("forward-char") == nullptr);

    request->set_commands(commands + 1, 1);
    REQUIRE(request->find_command("parameter-end") == nullptr);
    REQUIRE(request->find_command("parameter-begin") == tib::begin_of_line);

    request->set_commands(nullptr, 0);
    REQUIRE(request->find_command("parameter-begin") == nullptr);
    REQUIRE(request->find_command(nullptr) == nullptr);
}

TEST_CASE("Parameter request commands")
{
    auto context = std::make_shared<tib::editor_context>();
    context->initialize("original");
    context->add_bindings(tib::make_default_key_table(), tib::binding_policy::exclusive);
    auto request = std::make_shared<tib::parameter_request>();
    request->initial_text = "abc";
    auto request_table = std::make_shared<tib::key_table>();
    auto request_tables = make_test_tables({ request_table });
    request->bindings = request_tables;

    SECTION("request commands shadow globals without changing other editors")
    {
        auto other_owner = std::make_shared<tib::editor_context>();
        auto& other = *other_owner;
        other.initialize();
        auto other_request = std::make_shared<tib::parameter_request>();
        other_request->bindings = make_test_tables({ std::make_shared<tib::key_table>() });
        static const tib::editor_command other_commands[] =
        {
            { "parameter-end", tib::begin_of_line },
        };
        other_request->set_commands(other_commands);
        REQUIRE(other.start_read_parameter(other_request));

        static const tib::editor_command commands[] =
        {
            { "parameter-end", tib::end_of_line },
            { "FORWARD-CHAR", tib::begin_of_line },
        };
        request->set_commands(commands);
        request_table->add("\t", tib::binding_target_func("PARAMETER-END"));
        request_table->add("\006", tib::binding_target_func("forward-char"));
        REQUIRE(context->find_available_command("parameter-end") == nullptr);
        REQUIRE(context->start_read_parameter(request));
        REQUIRE(context->find_available_command("PaRaMeTeR-EnD") == tib::end_of_line);
        REQUIRE(context->find_available_command("forward-char") == tib::begin_of_line);
        REQUIRE(context->find_available_command("backward-char") == tib::backward_char);
        REQUIRE(context->find_available_command(nullptr) == nullptr);
        REQUIRE(context->find_available_command("missing-command") == nullptr);
        REQUIRE(tib::editor_context::lookup_registered_command("parameter-end") == nullptr);
        REQUIRE(tib::editor_context::lookup_registered_command("forward-char") == tib::forward_char);
        REQUIRE(other.find_available_command("parameter-end") == tib::begin_of_line);
        REQUIRE(other.find_available_command("forward-char") == tib::forward_char);

        tib::binding_resolver resolver;
        resolver.add_target(context);
        auto resolved = resolver.step('\t');
        REQUIRE(resolved.is_func_name("parameter-end"));
        REQUIRE(resolved.dispatch());
        REQUIRE(context->get_caret() == 3);
        REQUIRE(context->get_last_command_func() == tib::end_of_line);
        resolved = resolver.step('\006');
        REQUIRE(resolved.dispatch());
        REQUIRE(context->get_caret() == 0);
        // This binding comes from the normal parameter editing table.
        REQUIRE(resolver.step('\033').more());
        REQUIRE(resolver.step('[').more());
        resolved = resolver.step('F');
        REQUIRE(resolved.dispatch());
        REQUIRE(context->get_caret() == 3);

        context->cancel_read_parameter();
        REQUIRE(context->find_available_command("parameter-end") == nullptr);
        REQUIRE(context->find_available_command("forward-char") == tib::forward_char);
        REQUIRE(context->get_text() == "original");
        REQUIRE(other.find_available_command("parameter-end") == tib::begin_of_line);
    }

    SECTION("caller-owned commands and dynamic names remain valid through acceptance")
    {
        const tib::cstring name("parameter-accept");
        const tib::editor_command commands[] =
        {
            { name.c_str(), accept_test_parameter },
        };
        request->set_commands(commands);
        request_table->add("\r", tib::binding_target_func(name.c_str()));
        REQUIRE(context->start_read_parameter(request));
        REQUIRE(context->find_available_command("parameter-accept") == accept_test_parameter);

        tib::binding_resolver resolver;
        resolver.add_target(context);
        auto resolved = resolver.step('\r');
        REQUIRE(resolved.is_func_name("parameter-accept"));
        REQUIRE(resolved.dispatch());
        REQUIRE(!context->is_read_parameter());
        REQUIRE(context->find_available_command("parameter-accept") == nullptr);
        REQUIRE(context->get_text() == "originalabc");
        REQUIRE(!context->is_done());
    }

    SECTION("one command array can be reused by requests that end independently")
    {
        static const tib::editor_command commands[] =
        {
            { "parameter-end", tib::end_of_line },
        };
        auto other_owner = std::make_shared<tib::editor_context>();
        auto& other = *other_owner;
        other.initialize();
        auto other_request = std::make_shared<tib::parameter_request>();
        other_request->bindings = make_test_tables({ std::make_shared<tib::key_table>() });
        other_request->set_commands(commands);
        request->set_commands(commands);
        REQUIRE(context->start_read_parameter(request));
        REQUIRE(other.start_read_parameter(other_request));
        context->reset_state();
        REQUIRE(!context->is_read_parameter());
        REQUIRE(context->find_available_command("parameter-end") == nullptr);
        REQUIRE(other.find_available_command("parameter-end") == tib::end_of_line);
        other.set_done();
        REQUIRE(!other.is_read_parameter());
        REQUIRE(other.find_available_command("parameter-end") == nullptr);
    }

    SECTION("additional tables share resolution and later tables override earlier tables")
    {
        auto first = request_table;
        REQUIRE(first->add("\t", tib::binding_target_func("begin-of-line")));
        REQUIRE(first->add("\006", tib::binding_target_func("end-of-line")));
        REQUIRE(first->add("\033x", tib::binding_target_func("begin-of-line")));
        auto second = std::make_shared<tib::key_table>();
        REQUIRE(second->add("\t", tib::binding_target_func("end-of-line")));
        REQUIRE(second->add("\033[F", tib::binding_target_func("begin-of-line")));
        REQUIRE(second->add("\033xy", tib::binding_target_func("end-of-line")));
        request_tables->push_back(second);
        REQUIRE(context->start_read_parameter(request));
        tib::binding_resolver resolver;
        resolver.add_target(context);

        auto resolved = resolver.step('\t');
        REQUIRE(resolved.is_func_name("end-of-line"));
        REQUIRE(resolved.dispatch());
        REQUIRE(context->get_caret() == 3);
        REQUIRE(resolver.step('\033').more());
        REQUIRE(resolver.step('[').more());
        resolved = resolver.step('F');
        REQUIRE(resolved.is_func_name("begin-of-line"));
        REQUIRE(resolved.dispatch());
        REQUIRE(context->get_caret() == 0);
        resolved = resolver.step('\006');
        REQUIRE(resolved.is_func_name("end-of-line"));
        REQUIRE(resolved.dispatch());
        REQUIRE(context->get_caret() == 3);
        REQUIRE(resolver.step('\033').more());
        REQUIRE(resolver.step('[').more());
        resolved = resolver.step('D');
        REQUIRE(resolved.is_func_name("backward-char"));
        REQUIRE(resolved.dispatch());
        REQUIRE(context->get_caret() == 2);
        REQUIRE(resolver.step('\033').more());
        REQUIRE(resolver.step('x').ambiguous());
        resolved = resolver.step('y');
        REQUIRE(resolved.is_func_name("end-of-line"));
        REQUIRE(resolved.dispatch());
        REQUIRE(context->get_caret() == 3);
    }

    SECTION("a supplied accept binding preserves the built-in parameter bindings")
    {
        static const tib::editor_command commands[] =
        {
            { "parameter-accept", accept_test_parameter },
        };
        request->set_commands(commands);
        REQUIRE(request_table->add("\r", tib::binding_target_func("parameter-accept")));
        REQUIRE(context->start_read_parameter(request));
        tib::binding_resolver resolver;
        resolver.add_target(context);
        REQUIRE(resolver.step('\033').more());
        REQUIRE(resolver.step('[').more());
        auto resolved = resolver.step('C');
        REQUIRE(resolved.is_func_name("forward-char"));
        REQUIRE(resolved.dispatch());
        REQUIRE(context->get_caret() == 1);
        resolved = resolver.step('\r');
        REQUIRE(resolved.is_func_name("parameter-accept"));
        REQUIRE(resolved.dispatch());
        REQUIRE(!context->is_read_parameter());
        REQUIRE(context->get_text() == "originalabc");
    }

    SECTION("requests without additional commands keep global lookup")
    {
        REQUIRE(context->start_read_parameter(request));
        REQUIRE(context->find_available_command("forward-char") == tib::forward_char);
        context->cancel_read_parameter();
        request->bindings = make_test_tables({ std::make_shared<tib::key_table>() });
        request->set_commands(nullptr, 0);
        REQUIRE(context->start_read_parameter(request));
        REQUIRE(context->find_available_command("forward-char") == tib::forward_char);
    }
}

struct object_parameter_consumer;

struct object_parameter_request : tib::parameter_request
{
    object_parameter_request()
    {
        auto table = std::make_shared<tib::key_table>();
        table->add("\r", tib::binding_target_func("object-parameter-accept"));
        bindings = make_test_tables({ table });
        static const tib::editor_command commands[] = {
            { "object-parameter-accept", accept },
        };
        set_commands(commands);
    }

    static int32_t accept(tib::editor_context& ctx, int32_t, const char*, const tib::resolved_binding*);
    void on_end(tib::editor_context& ctx, bool canceled) override;

    tib::cstring result;
    int commands = 0;
    int ends = 0;
    bool canceled = false;
};

struct object_parameter_consumer : tib::editor_context
{
    std::shared_ptr<object_parameter_request> request;
};

int32_t object_parameter_request::accept(tib::editor_context& ctx, int32_t, const char*, const tib::resolved_binding*)
{
    // The consumer owns the typed access path; the framework needs no lookup.
    auto request = static_cast<object_parameter_consumer&>(ctx).request;
    ++request->commands;
    return ctx.accept_read_parameter(request->result) ? 0 : -1;
}

void object_parameter_request::on_end(tib::editor_context& ctx, bool was_canceled)
{
    REQUIRE(static_cast<object_parameter_consumer&>(ctx).request.get() == this);
    parameter_request::on_end(ctx, was_canceled);
    REQUIRE(!get_handle());
    REQUIRE(!ctx.is_read_parameter());
    REQUIRE(ctx.get_text() == "original");
    REQUIRE(ctx.get_numeric_argument() == 7);
    ++ends;
    canceled = was_canceled;
}

TEST_CASE("A derived parameter request keeps its commands state and lifecycle together")
{
    auto context = std::make_shared<object_parameter_consumer>();
    context->initialize("original");
    context->set_numeric_argument(7);
    auto request = std::make_shared<object_parameter_request>();
    context->request = request;
    request->initial_text = "abc";
    const auto supplied = request->bindings;

    REQUIRE(context->start_read_parameter(request));
    const auto first = request->get_handle();
    REQUIRE(first == context->get_bindings().back().handle);
    REQUIRE(request->bindings == supplied);
    REQUIRE(supplied->size() == 1);
    REQUIRE(context->get_bindings().back().tables->size() == 2);

    tib::binding_resolver resolver;
    resolver.add_target(context);
    auto resolved = resolver.step('\r');
    REQUIRE(resolved.dispatch());
    REQUIRE(request->commands == 1);
    REQUIRE(request->ends == 1);
    REQUIRE(!request->canceled);
    REQUIRE(request->result == "abc");
    REQUIRE(!first);

    request->initial_text = "xyz";
    context->set_numeric_argument(7);
    REQUIRE(context->start_read_parameter(request));
    auto second = request->get_handle();
    REQUIRE(second != first);
    REQUIRE(request->bindings == supplied);
    REQUIRE(supplied->size() == 1);
    REQUIRE(context->get_bindings().back().tables->size() == 2);
    second.remove();
    REQUIRE(request->ends == 2);
    REQUIRE(request->canceled);
    REQUIRE(request->result == "abc");
}

TEST_CASE("Parameter request virtual end notification")
{
    struct request_type : tib::parameter_request
    {
        int calls = 0;
        bool expected_canceled = true;
        tib::cstring parameter;
        tib::binding_handle normal;
        void on_end(tib::editor_context& ctx, bool canceled) override
        {
            parameter_request::on_end(ctx, canceled);
            ++calls;
            REQUIRE(canceled == expected_canceled);
            REQUIRE(!ctx.is_read_parameter());
            REQUIRE(ctx.get_text() == "original");
            REQUIRE(ctx.get_anchor() == 2);
            REQUIRE(ctx.get_caret() == 5);
            REQUIRE(ctx.get_overwrite_mode());
            REQUIRE(ctx.get_numeric_argument() == 7);
            REQUIRE(ctx.get_bindings().size() == 1);
            REQUIRE(normal);
            if (!canceled)
                REQUIRE(parameter == "abc");
        }
    };

    auto context = std::make_shared<tib::editor_context>();
    context->initialize("original");
    context->set_selection(2, 5);
    context->set_overwrite_mode(true);
    context->set_numeric_argument(7);
    auto request = std::make_shared<request_type>();
    request->normal = context->add_bindings(tib::make_default_key_table(), tib::binding_policy::exclusive);
    request->initial_text = "abc";
    REQUIRE(context->start_read_parameter(request));
    REQUIRE(request->calls == 0);

    SECTION("acceptance")
    {
        request->expected_canceled = false;
        REQUIRE(context->accept_read_parameter(request->parameter));
        REQUIRE(request->parameter == "abc");
        REQUIRE(!context->accept_read_parameter(request->parameter));
    }

    SECTION("explicit cancellation")
    {
        context->cancel_read_parameter();
        context->cancel_read_parameter();
    }

    SECTION("reset")
    {
        context->reset_state();
    }

    SECTION("done")
    {
        context->set_done();
    }

    SECTION("initialize")
    {
        context->initialize("replacement");
        REQUIRE(context->get_text() == "replacement");
    }

    SECTION("transfer text")
    {
        tib::cstring text;
        context->transfer_text(text);
        REQUIRE(text == "original");
    }

    SECTION("removing the request binding cancels and restores the operation")
    {
        auto handle = context->get_bindings().back().handle;
        handle.remove();
        REQUIRE(context->get_text() == "original");
    }

    SECTION("the caller starts the next request after completion returns")
    {
        request->expected_canceled = false;
        REQUIRE(context->accept_read_parameter(request->parameter));
        REQUIRE(context->start_read_parameter(std::make_shared<tib::parameter_request>()));
        context->cancel_read_parameter();
    }

    REQUIRE(request->calls == 1);
}

TEST_CASE("Reset notification cleans up the old input before initialization replaces it")
{
    struct callbacks : tib::editor_callbacks
    {
        int calls = 0;
        void on_dispatched(tib::editor_context& ctx, const char* name) override
        {
            REQUIRE(name == nullptr);
            REQUIRE(!ctx.is_read_parameter());
            REQUIRE(ctx.get_text() == "original");
            REQUIRE(ctx.get_named_value("old-state") == nullptr);
            REQUIRE(ctx.get_last_command_func() == nullptr);
            ++calls;
            ctx.insert_text("cleanup");
        }
    } callback;
    auto context = std::make_shared<tib::editor_context>();
    context->initialize("original");
    context->set_named_value("old-state", "value");
    context->set_callbacks(&callback);
    auto request = std::make_shared<tib::parameter_request>();
    request->initial_text = "parameter";
    REQUIRE(context->start_read_parameter(request));

    SECTION("Reset notifies after restoring the original editing state")
    {
        context->reset_state();
        REQUIRE(context->get_text() == "originalcleanup");
    }
    SECTION("Initialize notifies before installing the replacement input")
    {
        context->initialize("replacement");
        REQUIRE(context->get_text() == "replacement");
    }
    REQUIRE(callback.calls == 1);
}

TEST_CASE("Rejected parameter request does not call end callback")
{
    auto context = std::make_shared<tib::editor_context>();
    context->initialize();
    auto request = std::make_shared<counted_parameter_request>();
    request->initial_text = "x";
    request->max_length = 0;
    REQUIRE(!context->start_read_parameter(request));
    context->cancel_read_parameter();
    tib::cstring parameter;
    REQUIRE(!context->accept_read_parameter(parameter));
    REQUIRE(request->calls == 0);
}

TEST_CASE("Parameter request max length belongs to its buffer")
{
    auto context = std::make_shared<tib::editor_context>();
    context->initialize("abc");
    context->set_max_length(4);

    auto request = std::make_shared<counted_parameter_request>();
    request->max_length = 2;
    REQUIRE(context->start_read_parameter(request));
    context->insert_text("xyz");
    REQUIRE(context->get_text() == "xy");

    // Applies to the original buffer, not the parameter buffer.
    context->set_max_length(5);
    context->insert_text("z");
    REQUIRE(context->get_text() == "xy");

    context->cancel_read_parameter();
    REQUIRE(context->get_text() == "abc");
    context->set_caret(3);
    context->insert_text("defgh");
    REQUIRE(context->get_text() == "abcde");
}

TEST_CASE("Parameter request backspace")
{
    auto context = std::make_shared<tib::editor_context>();
    context->initialize("original");
    context->set_selection(2, 5);
    context->set_overwrite_mode(true);
    context->set_numeric_argument(7);
    const auto normal = context->add_bindings(tib::make_default_key_table(), tib::binding_policy::exclusive);
    REQUIRE(!context->is_read_parameter());

    auto request = std::make_shared<counted_parameter_request>();
    request->bindings = make_test_tables({ std::make_shared<tib::key_table>() });
    REQUIRE(context->start_read_parameter(request));
    REQUIRE(context->is_read_parameter());
    const auto request_bindings = context->get_bindings().back().handle;
    tib::cstring output;
    test_output_stream capture(output);

    SECTION("empty input cancels before numeric repetition")
    {
        context->set_numeric_argument(4);
    }

    SECTION("deleting the last character needs another backspace to cancel")
    {
        context->insert_text("x");
        invoke_command(*context, "del-char-left");
        REQUIRE(context->is_read_parameter());
        REQUIRE(context->get_text() == "");
        REQUIRE(context->get_caret() == 0);
    }

    SECTION("deleting a selection needs another backspace to cancel")
    {
        context->insert_text("abc");
        context->set_selection(3, 0);
        invoke_command(*context, "del-char-left");
        REQUIRE(context->is_read_parameter());
        REQUIRE(context->get_text() == "");
        REQUIRE(context->get_caret() == 0);
    }

    SECTION("nonempty input at caret zero stays active")
    {
        context->insert_text("abc");
        context->set_caret(0);
        invoke_command(*context, "del-char-left");
        REQUIRE(context->is_read_parameter());
        REQUIRE(context->get_text() == "abc");
        REQUIRE(context->get_caret() == 0);
        REQUIRE(capture.get_ding_count() == 1);
        return;
    }

    SECTION("normal deletion in nonempty input stays active")
    {
        context->insert_text("abc");
        context->set_caret(2);
        invoke_command(*context, "del-char-left");
        REQUIRE(context->is_read_parameter());
        REQUIRE(context->get_text() == "ac");
        REQUIRE(context->get_caret() == 1);
        REQUIRE(capture.get_ding_count() == 0);
        return;
    }

    tib::binding_resolver resolver;
    resolver.add_target(context);
    auto resolved = resolver.step('\177');
    REQUIRE(resolved.is_func_name("del-char-left"));
    REQUIRE(resolved.dispatch());
    REQUIRE(!context->is_read_parameter());
    REQUIRE(request->calls == 1);
    REQUIRE(request->canceled);
    REQUIRE(!request_bindings);
    REQUIRE(normal);
    REQUIRE(context->get_text() == "original");
    REQUIRE(context->get_anchor() == 2);
    REQUIRE(context->get_caret() == 5);
    REQUIRE(context->get_overwrite_mode());
    REQUIRE(!context->has_numeric_argument());
    REQUIRE(context->get_numeric_argument() == 1);
    REQUIRE(!context->is_done());
    REQUIRE(capture.get_ding_count() == 0);
}

TEST_CASE("Backspace on empty input without a parameter request")
{
    tib::editor_context context;
    context.initialize();
    tib::cstring output;
    test_output_stream capture(output);
    invoke_command(context, "del-char-left");
    REQUIRE(!context.is_read_parameter());
    REQUIRE(!context.is_done());
    REQUIRE(context.get_text() == "");
    REQUIRE(capture.get_ding_count() == 1);
}

TEST_CASE("Parameter request default key table")
{
    auto context = std::make_shared<tib::editor_context>();
    context->initialize("original");
    context->add_bindings(tib::make_default_key_table(), tib::binding_policy::exclusive);
    auto custom = make_self_insert_key_table();
    REQUIRE(custom->add("\006", tib::binding_target_func("host-forward")));
    REQUIRE(custom->add("\t", tib::binding_target_func("parameter-end")));
    REQUIRE(custom->add("\001", tib::binding_target_func("parameter-begin")));

    auto request = std::make_shared<tib::parameter_request>();
    request->initial_text = "abc";
    auto first = std::make_shared<tib::key_table>();
    auto second = std::make_shared<tib::key_table>();
    REQUIRE(first->add("\r", tib::binding_target_func("parameter-accept")));
    REQUIRE(first->add("\001", tib::binding_target_func("parameter-end")));
    REQUIRE(first->add("\t", tib::binding_target_func("parameter-end")));
    REQUIRE(second->add("\t", tib::binding_target_func("parameter-begin")));
    request->bindings = make_test_tables({ first, second });
    static const tib::editor_command commands[] =
    {
        { "host-forward", tib::forward_char },
        { "parameter-begin", tib::begin_of_line },
        { "parameter-end", tib::end_of_line },
        { "parameter-accept", accept_test_parameter },
    };
    request->set_commands(commands);

    bool use_custom = false;
    SECTION("the built-in table remains the default")
    {
    }
    SECTION("a context table replaces the built-in table")
    {
        use_custom = true;
        context->set_read_parameter_base_bindings(custom);
    }
    SECTION("a request can omit the built-in table")
    {
        request->no_base_bindings = true;
    }
    SECTION("a request can omit the custom context table")
    {
        use_custom = true;
        context->set_read_parameter_base_bindings(custom);
        request->no_base_bindings = true;
    }
    SECTION("nullptr restores the built-in table")
    {
        context->set_read_parameter_base_bindings(custom);
        context->set_read_parameter_base_bindings(nullptr);
    }

    // Hosts using their own tables need not register any tib command names.
    std::vector<std::pair<tib::cstring, tib::editor_command_func_t>> saved_commands;
    MAKE_CLEANUP([&saved_commands]()
    {
        if (!saved_commands.empty())
        {
            tib::editor_context::clear_all_commands();
            for (const auto& command : saved_commands)
                tib::editor_context::register_command(command.first.c_str(), command.second);
        }
    });
    const bool skip = request->no_base_bindings;
    if (use_custom || skip)
    {
        for (const auto& command : tib::editor_context::get_registered_commands())
            saved_commands.emplace_back(command.first, command.second);
        tib::editor_context::clear_all_commands();
    }
    REQUIRE(context->start_read_parameter(request));
    const auto& group = context->get_bindings().back();
    REQUIRE(group.policy == tib::binding_policy::exclusive);
    const auto& tables = *group.tables;
    REQUIRE(tables.size() == (skip ? 2 : 3));
    REQUIRE(tables[tables.size() - 2] == first);
    REQUIRE(tables.back() == second);
    if (use_custom && !skip)
        REQUIRE(tables.front() == custom);

    tib::binding_resolver resolver;
    resolver.add_target(context);

    // The request overrides the context table; later request tables win.
    auto resolved = resolver.step('\001');
    REQUIRE(resolved.is_func_name("parameter-end"));
    REQUIRE(resolved.dispatch());
    REQUIRE(context->get_caret() == 3);
    resolved = resolver.step('\t');
    REQUIRE(resolved.is_func_name("parameter-begin"));
    REQUIRE(resolved.dispatch());
    REQUIRE(context->get_caret() == 0);

    resolved = resolver.step('\006');
    if (use_custom && !skip)
    {
        REQUIRE(resolved.is_func_name("host-forward"));
        REQUIRE(resolved.dispatch());
        REQUIRE(context->get_caret() == 1);
    }
    else
        REQUIRE(resolved.outcome == tib::dispatch_outcome::miss);

    // No built-in or normal editor bindings may leak into custom/skip mode.
    resolved = resolver.step('\007');
    if (use_custom || skip)
        REQUIRE(resolved.outcome == tib::dispatch_outcome::miss);
    else
        REQUIRE(resolved.is_func_name("abort"));

    resolved = resolver.step('\r');
    REQUIRE(resolved.is_func_name("parameter-accept"));
    REQUIRE(resolved.dispatch());
    REQUIRE(!context->is_read_parameter());
    REQUIRE(context->get_text() == "originalabc");

    // The normal editor bindings are restored after acceptance.
    resolved = resolver.step('\007');
    REQUIRE(resolved.is_func_name("abort"));
}

TEST_CASE("Ending a parameter request removes only its binding group")
{
    auto context = std::make_shared<tib::editor_context>();
    context->initialize("original");
    auto normal = tib::make_default_key_table();
    normal->add("!", tib::binding_target_func("accept-line"));
    const auto normal_handle = context->add_bindings(normal, tib::binding_policy::exclusive);
    auto request = std::make_shared<tib::parameter_request>();
    request->initial_text = "abc";
    request->bindings = make_test_tables({ std::make_shared<tib::key_table>(), std::make_shared<tib::key_table>() });
    const std::weak_ptr<const tib::key_table> first_table = request->bindings->front();
    const std::weak_ptr<const tib::key_table> second_table = request->bindings->back();
    REQUIRE(context->start_read_parameter(request));
    const auto request_handle = context->get_bindings().back().handle;
    const std::weak_ptr<const tib::key_table_list> request_tables = context->get_bindings().back().tables;
    request.reset(); // The editor now owns the request through its active scope.

    auto later = std::make_shared<tib::key_table>();
    later->add("\006", tib::binding_target_func("begin-of-line"));
    const auto later_handle = context->add_bindings(later);
    tib::binding_resolver resolver;
    resolver.add_target(context);
    REQUIRE(resolver.step('!').is_func_name("self-insert"));

    const auto verify_request_ended = [&]()
    {
        REQUIRE(!context->is_read_parameter());
        REQUIRE(!request_handle);
        REQUIRE(request_tables.expired());
        REQUIRE(first_table.expired());
        REQUIRE(second_table.expired());
        REQUIRE(normal_handle);
        REQUIRE(later_handle);
        REQUIRE(context->get_bindings().size() == 2);
        REQUIRE(resolver.step('!').is_func_name("accept-line"));
        REQUIRE(resolver.step('\006').is_func_name("begin-of-line"));
    };

    SECTION("Cancel")
    {
        context->cancel_read_parameter();
        verify_request_ended();
    }

    SECTION("Accept")
    {
        tib::cstring parameter;
        REQUIRE(context->accept_read_parameter(parameter));
        REQUIRE(parameter == "abc");
        verify_request_ended();
    }

    SECTION("Reset")
    {
        context->reset_state();
        verify_request_ended();
    }

    SECTION("Done")
    {
        context->set_done();
        verify_request_ended();
    }

    SECTION("Initialize")
    {
        context->initialize("replacement");
        verify_request_ended();
    }
}

class completion_context : public tib::editor_context, public tib::editor_callbacks
{
public:
    completion_context() { set_callbacks(this); }

    static int32_t start_completion(tib::editor_context& ctx, int32_t, const char*, const tib::resolved_binding*)
    {
        auto& self = static_cast<completion_context&>(ctx);
        self.completion = self.add_bindings(self.table, self.policy);
        return 0;
    }

    static int32_t end_completion(tib::editor_context& ctx, int32_t, const char*, const tib::resolved_binding*)
    {
        auto& self = static_cast<completion_context&>(ctx);
        self.completion.remove();
        return 0;
    }

    void on_binding_fallback(tib::editor_context& ctx, const tib::binding_handle& handle_crossed) override
    {
        REQUIRE(handle_crossed == completion);
        fallbacks.push_back(handle_crossed);
        completion.remove();
    }

    void do_display(tib::editor_context&) override {}

    std::shared_ptr<tib::key_table> table = std::make_shared<tib::key_table>();
    tib::binding_policy policy = tib::binding_policy::fallback;
    tib::binding_handle completion;
    std::vector<tib::binding_handle> fallbacks;
};

TEST_CASE("Parameter request binding sub-modes")
{
    auto context = std::make_shared<completion_context>();
    context->initialize("original");
    auto normal = tib::make_default_key_table(true);
    normal->add("\t", tib::binding_target_func("test-start-completion"));
    const auto normal_handle = context->add_bindings(normal);
    auto outer = std::make_shared<tib::key_table>();
    outer->add("!", tib::binding_target_func("accept-line"));
    const auto outer_handle = context->add_bindings(outer);
    tib::editor_context::register_command("test-start-completion", completion_context::start_completion);
    tib::editor_context::register_command("test-end-completion", completion_context::end_completion);
    context->table->add("\006", tib::binding_target_func("begin-of-line"));
    context->table->add("\r", tib::binding_target_func("test-end-completion"));
    auto request = std::make_shared<tib::parameter_request>();
    request->initial_text = "abc";
    auto request_table = std::make_shared<tib::key_table>();
    request->bindings = make_test_tables({ request_table });
    request_table->add("\t", tib::binding_target_func("test-start-completion"));
    request_table->add("\006", tib::binding_target_func("end-of-line"));
    request_table->add("\005", tib::binding_target_func("end-of-line"));
    request_table->add("\r", tib::binding_target_func("test-accept-parameter"));
    static const tib::editor_command commands[] =
    {
        { "test-accept-parameter", accept_test_parameter },
    };
    request->set_commands(commands);
    REQUIRE(context->start_read_parameter(request));
    tib::binding_resolver resolver;
    resolver.add_target(context);

    SECTION("A global command enters completion and receives fallback by handle")
    {
        auto resolved = resolver.step('\t');
        REQUIRE(resolved.is_func_name("test-start-completion"));
        REQUIRE(resolved.dispatch());
        REQUIRE(context->completion);
        context->set_caret(3);
        resolved = resolver.step('\006');
        REQUIRE(resolved.is_func_name("begin-of-line"));
        REQUIRE(resolved.dispatch());
        REQUIRE(context->get_caret() == 0);
        REQUIRE(context->fallbacks.empty());
        // The request's binding must be used after the completion group misses.
        resolved = resolver.step('\005');
        REQUIRE(resolved.is_func_name("end-of-line"));
        REQUIRE(context->fallbacks.empty());
        REQUIRE(resolved.dispatch());
        REQUIRE(context->get_caret() == 3);
        REQUIRE(context->is_read_parameter());
        REQUIRE(!context->completion);
        REQUIRE(context->fallbacks.size() == 1);
        REQUIRE(!context->fallbacks[0]);
        // The normal host binding is still hidden by the parameter boundary.
        REQUIRE(resolver.step('!').is_func_name("self-insert"));
    }

    SECTION("An exclusive completion mode can prohibit fallthrough")
    {
        context->policy = tib::binding_policy::exclusive;
        REQUIRE(resolver.step('\t').dispatch());
        REQUIRE(resolver.step('\005').outcome == tib::dispatch_outcome::miss);
        REQUIRE(context->fallbacks.empty());
        context->completion.remove();
        REQUIRE(resolver.step('\005').is_func_name("end-of-line"));
    }

    SECTION("Enter exits completion before it can accept the request")
    {
        REQUIRE(resolver.step('\t').dispatch());
        REQUIRE(resolver.step('\r').dispatch());
        REQUIRE(!context->completion);
        REQUIRE(context->is_read_parameter());
        REQUIRE(context->get_text() == "abc");
        REQUIRE(resolver.step('\r').dispatch());
        REQUIRE(!context->is_read_parameter());
        REQUIRE(context->get_text() == "originalabc");
        REQUIRE(normal_handle);
        REQUIRE(outer_handle);
        // The same global completion command also works in normal editing.
        REQUIRE(resolver.step('\t').dispatch());
        REQUIRE(context->completion);
    }
}

TEST_CASE("Numeric argument bindings restore outer registrations")
{
    auto context = std::make_shared<completion_context>();
    context->initialize();
    auto tables = std::make_shared<tib::key_table_list>();
    tables->push_back(tib::make_default_key_table(true));
    auto host = std::make_shared<tib::key_table>();
    host->add("x", tib::binding_target_func("begin-of-line"));
    tables->push_back(host);
    const auto host_handle = context->add_bindings(tables);
    tib::binding_resolver resolver;
    resolver.add_target(context);

    SECTION("Switching argument tables and ending argument mode preserves outer bindings")
    {
        REQUIRE(context->universal_argument());
        REQUIRE(context->numeric_digit('2'));
        REQUIRE(context->get_numeric_argument() == 2);
        context->clear_numeric_argument();
        REQUIRE(context->get_bindings().size() == 1);
        REQUIRE(host_handle);
        REQUIRE(resolver.step('x').is_func_name("begin-of-line"));
    }

    SECTION("Numeric fallback only retires its own group")
    {
        REQUIRE(context->universal_argument());
        auto resolved = resolver.step('x');
        REQUIRE(resolved.is_func_name("begin-of-line"));
        REQUIRE(resolved.dispatch());
        REQUIRE(context->get_bindings().size() == 1);
        REQUIRE(host_handle);
        REQUIRE(context->fallbacks.empty());
    }

    SECTION("A request hides and restores an existing host mode")
    {
        auto request = std::make_shared<tib::parameter_request>();
        request->bindings = make_test_tables({ std::make_shared<tib::key_table>() });
        REQUIRE(context->start_read_parameter(request));
        REQUIRE(resolver.step('x').is_func_name("self-insert"));
        context->cancel_read_parameter();
        REQUIRE(host_handle);
        REQUIRE(resolver.step('x').is_func_name("begin-of-line"));
    }
}

static void dispatch_recorded_input(tib::binding_resolver& resolver, const char* input, size_t len=tib::c_auto_length)
{
    len = tib::resolve_auto_length(len, input);
    for (size_t i = 0; i < len; ++i)
    {
        auto resolved = resolver.step(uint8_t(input[i]));
        if (!resolved.more())
            REQUIRE(resolved.dispatch());
    }
    REQUIRE(!resolver.pending());
}

static void dispatch_recorded_playback(tib::binding_resolver& resolver)
{
    while (tib::term_in_available(0))
    {
        const auto key = tib::term_in();
        REQUIRE(tib::is_input_byte(key));
        auto resolved = resolver.step(uint8_t(key));
        if (!resolved.more())
            REQUIRE(resolved.dispatch());
    }
    REQUIRE(!resolver.pending());
}

TEST_CASE("Keyboard macro recorder belongs to the input stream")
{
    auto context = std::make_shared<tib::editor_context>();
    context->initialize();
    auto table = tib::make_default_key_table();
    REQUIRE(add_binding(*table, "\030(", "start-kbd-macro"));
    REQUIRE(add_binding(*table, "\030)", "end-kbd-macro"));
    REQUIRE(add_binding(*table, "\030e", "call-last-kbd-macro"));
    context->add_bindings(table, tib::binding_policy::exclusive);
    tib::binding_resolver resolver;
    resolver.add_target(context);
    REQUIRE(!resolver.get_macro_recorder_if_recording());

    const bool optimize_self_insert = tib::g_optimize_self_insert;
    MAKE_CLEANUP([optimize_self_insert]() { tib::g_optimize_self_insert = optimize_self_insert; });
    tib::g_optimize_self_insert = true;
    test_input_stream input("bc");
    auto resolved = resolver.step('a');
    REQUIRE(!resolved.get_macro_recorder_if_recording());
    REQUIRE(resolved.dispatch());
    REQUIRE(input.empty());
    REQUIRE(context->get_text() == "abc");
    REQUIRE(!resolver.get_macro_recorder_if_recording());

    // Ending a recording leaves an idle recorder untouched.
    dispatch_recorded_input(resolver, "\030)");
    tib::binding_prober probe(&resolved);
    REQUIRE(!probe.step('y').get_macro_recorder_if_recording());
    REQUIRE(!resolver.get_macro_recorder_if_recording());

    dispatch_recorded_input(resolver, "\030(");
    auto recorder = resolver.get_macro_recorder();
    REQUIRE(recorder != nullptr);
    REQUIRE(resolver.get_macro_recorder_if_recording() == recorder);
    REQUIRE(resolved.get_macro_recorder() == recorder);
    REQUIRE(resolved.get_macro_recorder_if_recording() == recorder);
    REQUIRE(!probe.step('y').get_macro_recorder_if_recording());

    dispatch_recorded_input(resolver, "x\030)");
    REQUIRE(recorder->get_last_kbd_macro() == "x");
    REQUIRE(!resolver.get_macro_recorder_if_recording());
    REQUIRE(!resolved.get_macro_recorder_if_recording());
    dispatch_recorded_input(resolver, "\030)");
    REQUIRE(resolver.get_macro_recorder() == recorder);

    recorder->clear_kbd_macro();
    dispatch_recorded_input(resolver, "\030(\030)");
    REQUIRE(resolver.get_macro_recorder() == recorder);
    REQUIRE(recorder->get_last_kbd_macro().empty());
    tib::resolved_binding expired;
    REQUIRE(!expired.get_macro_recorder());
    REQUIRE(!expired.get_macro_recorder_if_recording());
}

TEST_CASE("Keyboard macros")
{
    auto context = std::make_shared<tib::editor_context>();
    context->initialize();
    auto table = tib::make_default_key_table(true/*numeric_argument*/);
    REQUIRE(add_binding(*table, "\030(", "start-kbd-macro"));
    REQUIRE(add_binding(*table, "\030)", "end-kbd-macro"));
    REQUIRE(add_binding(*table, "\030e", "call-last-kbd-macro"));
    context->add_bindings(table, tib::binding_policy::exclusive);
    tib::binding_resolver resolver;
    resolver.add_target(context);
    auto recorder = resolver.get_macro_recorder();
    MAKE_CLEANUP([]() { tib::term_clear_playback(); });

    SECTION("records commands and omits recording controls")
    {
        dispatch_recorded_input(resolver, "\030(");
        REQUIRE(recorder->is_recording_kbd_macro());
        REQUIRE(!recorder->has_last_kbd_macro());
        dispatch_recorded_input(resolver, "a");
        dispatch_recorded_input(resolver, "\030("); // Already recording.
        dispatch_recorded_input(resolver, "\030e"); // Cannot play while recording.
        dispatch_recorded_input(resolver, "\030)");
        REQUIRE(!recorder->is_recording_kbd_macro());
        REQUIRE(recorder->has_last_kbd_macro());
        REQUIRE(recorder->get_last_kbd_macro() == "a");
        REQUIRE(context->get_text() == "a");
    }

    SECTION("replays the recorded input")
    {
        REQUIRE(recorder->start_kbd_macro(false));
        dispatch_recorded_input(resolver, "x");
        REQUIRE(recorder->end_kbd_macro());
        REQUIRE(recorder->get_last_kbd_macro() == "x");

        context->set_numeric_argument(2);
        dispatch_recorded_input(resolver, "\030e");
        REQUIRE(tib::term_has_macro_input());
        dispatch_recorded_playback(resolver);
        REQUIRE(!tib::term_has_macro_input());
        REQUIRE(context->get_text() == "xxx");

        dispatch_recorded_input(resolver, "y\030(z\030)");
        REQUIRE(recorder->get_last_kbd_macro() == "z");
        REQUIRE(context->get_text() == "xxxyz");
        recorder->clear_kbd_macro();
        REQUIRE(!recorder->has_last_kbd_macro());
        REQUIRE(recorder->get_last_kbd_macro().empty());
    }

    SECTION("ending with a repeat excludes the ending command from playback")
    {
        dispatch_recorded_input(resolver, "\030(x");
        context->set_numeric_argument(3);
        dispatch_recorded_input(resolver, "\030)");
        REQUIRE(recorder->get_last_kbd_macro() == "x");
        dispatch_recorded_playback(resolver);
        REQUIRE(context->get_text() == "xxx");
    }

    SECTION("appending records playback into the same input stream")
    {
        dispatch_recorded_input(resolver, "\030(x\030)");
        context->set_numeric_argument(1);
        dispatch_recorded_input(resolver, "\030(");
        dispatch_recorded_playback(resolver);
        dispatch_recorded_input(resolver, "y\030)");
        REQUIRE(recorder->get_last_kbd_macro() == "xy");
        REQUIRE(context->get_text() == "xxy");
    }

    SECTION("records numeric self insert input once")
    {
        dispatch_recorded_input(resolver, "\030(\0333x\030)");
        REQUIRE(context->get_text() == "xxx");
        REQUIRE(recorder->get_last_kbd_macro() == "\0333x");
        dispatch_recorded_input(resolver, "\030e");
        dispatch_recorded_playback(resolver);
        REQUIRE(context->get_text() == "xxxxxx");
    }

    SECTION("records explicit self insert bindings including rejected keys")
    {
        tib::editor_context::register_command("test-macro-self-insert", tib::self_insert);
        REQUIRE(add_binding(*table, "y", "test-macro-self-insert"));
        REQUIRE(add_binding(*table, "\002", "test-macro-self-insert"));
        dispatch_recorded_input(resolver, "\030(y\002\030)");
        REQUIRE(context->get_text() == "y");
        REQUIRE(recorder->get_last_kbd_macro() == "y\002");
    }

    SECTION("records callback handled input")
    {
        struct callbacks : tib::editor_callbacks
        {
            bool on_dispatch(tib::editor_context&, const char*) override { return true; }
        } callback;
        context->set_callbacks(&callback);
        REQUIRE(recorder->start_kbd_macro(false));
        dispatch_recorded_input(resolver, "x");
        REQUIRE(recorder->end_kbd_macro());
        REQUIRE(context->get_text().empty());
        REQUIRE(recorder->get_last_kbd_macro() == "x");
        context->set_callbacks(nullptr);
    }

    SECTION("records misses without a selected dispatcher")
    {
        REQUIRE(recorder->start_kbd_macro(false));
        auto miss = resolver.step('\002');
        REQUIRE(miss.outcome == tib::dispatch_outcome::miss);
        REQUIRE(!miss.dispatch());
        REQUIRE(recorder->end_kbd_macro());
        REQUIRE(recorder->get_last_kbd_macro() == "\002");
    }

    SECTION("records quoted control bytes")
    {
        REQUIRE(add_binding(*table, "\021", "quoted-insert"));
        REQUIRE(recorder->start_kbd_macro(false));
        dispatch_recorded_input(resolver, "\021\002", 2);
        REQUIRE(recorder->end_kbd_macro());
        REQUIRE(recorder->get_last_kbd_macro().equals("\021\002", 2));
    }

    SECTION("records macro expansions once")
    {
        REQUIRE(table->add("\002", tib::binding_target_macro("xy")));
        REQUIRE(recorder->start_kbd_macro(false));
        dispatch_recorded_input(resolver, "\002");
        dispatch_recorded_playback(resolver);
        REQUIRE(recorder->end_kbd_macro());
        REQUIRE(context->get_text() == "xy");
        REQUIRE(recorder->get_last_kbd_macro() == "xy");
    }

    SECTION("records shadow fallback suffixes when replayed")
    {
        REQUIRE(add_binding(*table, "abc", "begin-of-line"));
        REQUIRE(recorder->start_kbd_macro(false));
        dispatch_recorded_input(resolver, "abx");
        dispatch_recorded_playback(resolver);
        REQUIRE(recorder->end_kbd_macro());
        REQUIRE(context->get_text() == "abx");
        REQUIRE(recorder->get_last_kbd_macro() == "abx");
    }

    SECTION("records all batched self insert bytes")
    {
        const bool optimize_self_insert = tib::g_optimize_self_insert;
        MAKE_CLEANUP([optimize_self_insert]() { tib::g_optimize_self_insert = optimize_self_insert; });
        tib::g_optimize_self_insert = true;
        REQUIRE(recorder->start_kbd_macro(false));
        test_input_stream stream("b\xce\xbb");
        dispatch_recorded_input(resolver, "a");
        REQUIRE(stream.empty());
        REQUIRE(context->get_text() == "ab\xce\xbb");
        REQUIRE(recorder->end_kbd_macro());
        REQUIRE(recorder->get_last_kbd_macro() == "ab\xce\xbb");

        test_input_stream unrecorded("ef");
        dispatch_recorded_input(resolver, "d");
        REQUIRE(context->get_text() == "ab\xce\xbb" "def");
        REQUIRE(recorder->start_kbd_macro(false));
        REQUIRE(recorder->end_kbd_macro());
        REQUIRE(recorder->get_last_kbd_macro().empty());
    }

    SECTION("resolution and probes do not record input")
    {
        REQUIRE(recorder->start_kbd_macro(false));
        REQUIRE(resolver.is_keyseq_recognized("abc", 3));
        auto unused = resolver.step('x');
        REQUIRE(unused.is_func_name("self-insert"));
        tib::binding_prober probe(&unused);
        auto probed = probe.step('y');
        REQUIRE(probed.is_func_name("self-insert"));
        REQUIRE(!probed.get_macro_recorder());
        REQUIRE(!probed.dispatch());
        REQUIRE(recorder->end_kbd_macro());
        REQUIRE(recorder->get_last_kbd_macro().empty());
    }

    SECTION("retaining the recorder does not retain the resolver")
    {
        std::shared_ptr<tib::macro_recorder> retained;
        tib::resolved_binding resolved;
        {
            tib::binding_resolver temporary;
            temporary.add_target(context);
            retained = temporary.get_macro_recorder();
            REQUIRE(retained->start_kbd_macro(false));
            resolved = temporary.step('x');
            REQUIRE(resolved.dispatch());
        }
        REQUIRE(!resolved.get_macro_recorder());
        REQUIRE(!resolved.dispatch());
        REQUIRE(retained->end_kbd_macro());
        REQUIRE(retained->get_last_kbd_macro() == "x");
    }

    SECTION("depth limit discards pending playback")
    {
        REQUIRE(recorder->start_kbd_macro(false));
        dispatch_recorded_input(resolver, "x");
        REQUIRE(recorder->end_kbd_macro());
        context->set_numeric_argument(tib::c_max_playback_depth + 1);
        dispatch_recorded_input(resolver, "\030e");
        REQUIRE(!tib::term_has_macro_input());
        REQUIRE(context->count_error_messages() == 1);
        REQUIRE(strstr(context->get_error_message(0), "Maximum macro execution depth exceeded") != nullptr);
    }

    SECTION("recording follows focus switches through a non editor dispatcher")
    {
        struct dialog_dispatcher : tib::dispatcher_target
        {
            tib::binding_resolver* resolver = nullptr;
            std::shared_ptr<tib::editor_context> fields[2];
            int active = 0;
            int32_t dispatch(const tib::cstring&, int32_t, const tib::binding_target*, const tib::resolved_binding*) noexcept override
            {
                active = 1 - active;
                resolver->clear_targets();
                resolver->add_target(weak_from_this());
                resolver->add_target(fields[active]);
                return 0;
            }
        };
        auto other = std::make_shared<tib::editor_context>();
        other->initialize();
        other->add_bindings(table, tib::binding_policy::exclusive);
        auto dialog = std::make_shared<dialog_dispatcher>();
        dialog->resolver = &resolver;
        dialog->fields[0] = context;
        dialog->fields[1] = other;
        auto navigation = std::make_shared<tib::key_table>();
        REQUIRE(add_binding(*navigation, "\t", "next-field"));
        dialog->add_bindings(navigation);
        resolver.clear_targets();
        resolver.add_target(dialog);
        resolver.add_target(context);

        dispatch_recorded_input(resolver, "\030(A\tB\030)");
        REQUIRE(context->get_text() == "A");
        REQUIRE(other->get_text() == "B");
        REQUIRE(recorder->get_last_kbd_macro() == "A\tB");

        dialog->active = 0;
        resolver.clear_targets();
        resolver.add_target(dialog);
        resolver.add_target(context);
        dispatch_recorded_input(resolver, "\030e");
        dispatch_recorded_playback(resolver);
        REQUIRE(context->get_text() == "AA");
        REQUIRE(other->get_text() == "BB");
    }

    SECTION("discarding the last keyseq does not expose earlier sequences")
    {
        struct nested_dispatcher : tib::dispatcher_target
        {
            tib::binding_resolver* resolver = nullptr;
            const char* nested_input = nullptr;
            int32_t dispatch(const tib::cstring&, int32_t, const tib::binding_target*, const tib::resolved_binding* resolved) noexcept override
            {
                dispatch_recorded_input(*resolver, nested_input);
                if (auto recorder = resolved->get_macro_recorder_if_recording())
                {
                    recorder->discard_last_recorded_keyseq();
                    recorder->discard_last_recorded_keyseq();
                }
                return 0;
            }
        };
        auto target = std::make_shared<nested_dispatcher>();
        target->resolver = &resolver;
        auto bindings = std::make_shared<tib::key_table>();
        REQUIRE(add_binding(*bindings, "a", "nested"));
        target->add_bindings(bindings);
        resolver.clear_targets();
        resolver.add_target(target);
        resolver.add_target(context);

        // A new sequence replaces the tracker. Discarding it, ending the
        // recording, or rejecting it never makes an earlier sequence current.
        for (const char* nested_input : { "b", "\030)", "\030e" })
        {
            recorder->clear_kbd_macro();
            target->nested_input = nested_input;
            REQUIRE(recorder->start_kbd_macro(false));
            dispatch_recorded_input(resolver, "a");
            if (recorder->is_recording_kbd_macro())
                REQUIRE(recorder->end_kbd_macro());
            REQUIRE(recorder->get_last_kbd_macro() == "a");
        }
    }

    SECTION("non editor dispatchers can discard their sequence")
    {
        struct discard_dispatcher : tib::dispatcher_target
        {
            bool record_extra_input = false;
            int32_t dispatch(const tib::cstring&, int32_t, const tib::binding_target*, const tib::resolved_binding* resolved) noexcept override
            {
                auto recorder = resolved->get_macro_recorder();
                if (record_extra_input)
                    REQUIRE(recorder->record_kbd_macro_input("!", 1));
                recorder->discard_last_recorded_keyseq();
                return 0;
            }
        };
        auto target = std::make_shared<discard_dispatcher>();
        auto bindings = std::make_shared<tib::key_table>();
        REQUIRE(add_binding(*bindings, "\t", "discard"));
        target->add_bindings(bindings);
        resolver.clear_targets();
        resolver.add_target(target);
        resolver.add_target(context);
        for (int prefix_length : { 0, 300 })
        {
            tib::cstring prefix;
            for (int i = 0; i < prefix_length; ++i)
                prefix.append("a");
            for (bool record_extra_input : { false, true })
            {
                recorder->clear_kbd_macro();
                target->record_extra_input = record_extra_input;
                REQUIRE(recorder->start_kbd_macro(false));
                dispatch_recorded_input(resolver, prefix.c_str(), prefix.length());
                dispatch_recorded_input(resolver, "\tb");
                REQUIRE(recorder->end_kbd_macro());
                tib::cstring expected(prefix);
                expected.append(record_extra_input ? "\t!b" : "b");
                REQUIRE(recorder->get_last_kbd_macro() == expected);
            }
        }
    }
}

TEST_CASE("Keyboard macro nesting depth")
{
    auto context = std::make_shared<tib::editor_context>();
    context->initialize();
    auto table = tib::make_default_key_table(true/*numeric_argument*/);
    REQUIRE(table->add("\030a", tib::binding_target_macro("x\030a")));
    REQUIRE(table->add("\030n", tib::binding_target_macro("mmmmmmmmmmmmmmmmmmmmmmmmmmmmmm")));
    REQUIRE(table->add("m", tib::binding_target_macro("y")));
    context->add_bindings(table, tib::binding_policy::exclusive);
    tib::binding_resolver resolver;
    resolver.add_target(context);
    MAKE_CLEANUP([]() { tib::term_clear_playback(); });

    SECTION("tail recursion reaches the depth limit")
    {
        dispatch_recorded_input(resolver, "\030a");
        dispatch_recorded_playback(resolver);
        REQUIRE(!tib::term_has_macro_input());
        REQUIRE(context->count_error_messages() == 1);
        REQUIRE(strstr(context->get_error_message(0), "Maximum macro execution depth exceeded") != nullptr);
        tib::cstring expected;
        for (int32_t i = 0; i < tib::c_max_playback_depth; ++i)
            expected.append("x");
        REQUIRE(context->get_text() == expected);
    }

    SECTION("consecutive nested macros do not accumulate depth")
    {
        dispatch_recorded_input(resolver, "\030n");
        dispatch_recorded_playback(resolver);
        REQUIRE(!tib::term_has_macro_input());
        REQUIRE(context->count_error_messages() == 0);
        REQUIRE(context->get_text() == "yyyyyyyyyyyyyyyyyyyyyyyyyyyyyy");
    }
}

static int32_t dummy_command(tib::editor_context&, int32_t, const char*, const tib::resolved_binding*)
{
    PREVENT_COMDAT_FOLDING();
    return 0;
}

// The low three key bits exclude A, B, and C, respectively.
static int32_t nested_last_command(tib::editor_context& ctx, int32_t key, const char* name, const tib::resolved_binding*)
{
    const int level = name[strlen(name) - 1] - 'a';
    if (key & (1 << level))
    {
        ctx.exclude_from_last_command();
        ctx.exclude_from_last_command();
    }
    if (key & 16)
        ctx.set_last_command("dummy-command", dummy_command);
    if (level < 2)
    {
        char next[] = "test-last-a";
        next[sizeof(next) - 2] += char(level + 1);
        const tib::binding_target binding = tib::binding_target_func(next);
        return ctx.dispatch("", key, &binding, nullptr);
    }
    return (key & 8) ? -1 : 0;
}

TEST_CASE("Last command exclusion")
{
    struct callbacks : tib::editor_callbacks
    {
        bool exclude = false;
        std::vector<tib::cstring> recorded;
        bool on_dispatch(tib::editor_context& ctx, const char*) override
        {
            if (exclude)
                ctx.exclude_from_last_command();
            return false;
        }
        void on_dispatched(tib::editor_context&, const char* name) override
        {
            recorded.emplace_back(name);
        }
    } callback;
    auto context_ptr = std::make_shared<tib::editor_context>();
    auto& context = *context_ptr;
    context.initialize("abc");
    tib::editor_context::register_command("test-last-a", nested_last_command);
    tib::editor_context::register_command("test-last-b", nested_last_command);
    tib::editor_context::register_command("test-last-c", nested_last_command);
    context.set_last_command("dummy-command", dummy_command);
    context.set_callbacks(&callback);

    SECTION("nested dispatches independently opt out while unwinding")
    {
        for (int mask = 0; mask < 8; ++mask)
        {
            context.set_last_command("dummy-command", dummy_command);
            callback.recorded.clear();
            const tib::binding_target binding = tib::binding_target_func("test-last-a");
            REQUIRE(context.dispatch("", mask, &binding, nullptr) == 0);

            const char* expected = "dummy-command";
            size_t recorded = 0;
            for (int level = 2; level >= 0; --level)
            {
                if (!(mask & (1 << level)))
                {
                    expected = level == 0 ? "test-last-a" : level == 1 ? "test-last-b" : "test-last-c";
                    REQUIRE(callback.recorded.size() > recorded);
                    REQUIRE(callback.recorded[recorded++] == expected);
                }
            }
            REQUIRE(callback.recorded.size() == recorded);
            REQUIRE(!strcmp(context.get_last_command_name(), expected));
            REQUIRE(context.get_last_command_func() == (mask == 7 ? dummy_command : nested_last_command));

            // Neither nested nor outer exclusions carry into the next dispatch.
            REQUIRE(dispatch_self_insert(context, "x", 'x') == 0);
            REQUIRE(!strcmp(context.get_last_command_name(), "self-insert"));
            REQUIRE(context.get_last_command_func() == tib::self_insert);
        }
    }

    SECTION("outside dispatch exclusion has no effect")
    {
        context.exclude_from_last_command();
        dispatch_macro_command(context, "", "test-last-c");
        REQUIRE(!strcmp(context.get_last_command_name(), "test-last-c"));
        REQUIRE(context.get_last_command_func() == nested_last_command);
        REQUIRE(callback.recorded.size() == 1);
    }

    SECTION("failed commands can exclude themselves without affecting later dispatches")
    {
        const tib::binding_target binding = tib::binding_target_func("test-last-c");
        REQUIRE(context.dispatch("", 4 | 8, &binding, nullptr) == -1);
        REQUIRE(!strcmp(context.get_last_command_name(), "dummy-command"));
        REQUIRE(context.get_last_command_func() == dummy_command);
        REQUIRE(callback.recorded.empty());
        REQUIRE(context.dispatch("", 0, &binding, nullptr) == 0);
        REQUIRE(context.get_last_command_func() == nested_last_command);
        REQUIRE(callback.recorded.size() == 1);
    }

    SECTION("explicit updates still record and notify during an excluded command")
    {
        context.set_last_command("self-insert", tib::self_insert);
        callback.recorded.clear();
        const tib::binding_target binding = tib::binding_target_func("test-last-c");
        REQUIRE(context.dispatch("", 4 | 16, &binding, nullptr) == 0);
        REQUIRE(!strcmp(context.get_last_command_name(), "dummy-command"));
        REQUIRE(context.get_last_command_func() == dummy_command);
        REQUIRE(callback.recorded.size() == 1);
        REQUIRE(callback.recorded[0] == "dummy-command");
    }

    SECTION("dispatch callbacks can exclude self insert")
    {
        callback.exclude = true;
        REQUIRE(dispatch_self_insert(context, "x", 'x') == 0);
        REQUIRE(context.get_text() == "abcx");
        REQUIRE(!strcmp(context.get_last_command_name(), "dummy-command"));
        REQUIRE(context.get_last_command_func() == dummy_command);
        REQUIRE(callback.recorded.empty());
        callback.exclude = false;
        REQUIRE(dispatch_self_insert(context, "y", 'y') == 0);
        REQUIRE(context.get_last_command_func() == tib::self_insert);
        REQUIRE(callback.recorded.size() == 1);
    }

    SECTION("numeric argument commands preserve the preceding command")
    {
        const tib::binding_target digit = tib::binding_target_func("digit-argument");
        const tib::binding_target universal = tib::binding_target_func("universal-argument");
        REQUIRE(context.dispatch("", '-', &digit, nullptr) == 0);
        REQUIRE(context.dispatch("", '2', &digit, nullptr) == 0);
        REQUIRE(context.get_numeric_argument() == -2);
        REQUIRE(!strcmp(context.get_last_command_name(), "dummy-command"));
        REQUIRE(context.get_last_command_func() == dummy_command);
        context.clear_numeric_argument();
        REQUIRE(context.dispatch("", 0, &universal, nullptr) == 0);
        REQUIRE(context.dispatch("", 0, &universal, nullptr) == 0);
        REQUIRE(context.dispatch("", '3', &digit, nullptr) == 0);
        REQUIRE(context.get_numeric_argument() == 3);
        REQUIRE(!strcmp(context.get_last_command_name(), "dummy-command"));
        REQUIRE(context.get_last_command_func() == dummy_command);
        REQUIRE(callback.recorded.empty());
        REQUIRE(dispatch_self_insert(context, "x", 'x') == 0);
        REQUIRE(context.get_text() == "abcxxx");
        REQUIRE(context.get_last_command_func() == tib::self_insert);
        REQUIRE(!context.has_numeric_argument());
        REQUIRE(callback.recorded.size() == 1);
    }
}

TEST_CASE("Prefix meta command")
{
    tib::editor_context context;
    context.initialize("abc");
    context.set_last_command("dummy-command", dummy_command);
    context.set_numeric_argument(3);
    context.set_mark_active();
    MAKE_CLEANUP([]() { tib::term_clear_playback(); });

    const tib::binding_target binding = tib::binding_target_func("prefix-meta");
    REQUIRE(context.dispatch("\030p", 'p', &binding, nullptr) == 0);
    REQUIRE(context.get_last_command_func() == dummy_command);
    REQUIRE(context.get_numeric_argument() == 3);
    REQUIRE(context.has_numeric_argument());
    REQUIRE(context.is_mark_active());
    REQUIRE(tib::term_in() == 0x1b);
}

TEST_CASE("Border definition")
{
    SECTION("set_border copies the definition")
    {
        tib::editor_context context;
        char left[] = "|";
        tib::border_definition border;
        border.left = left;
        context.set_border(&border);

        const tib::owned_border_definition* const copy = context.get_border();
        REQUIRE(copy != nullptr);
        REQUIRE(copy != &border);
        REQUIRE(copy->left != left);
        REQUIRE(!strcmp(copy->left, "|"));
        REQUIRE(copy->get_left_width() == 1);

        left[0] = '!';
        REQUIRE(!strcmp(context.get_border()->left, "|"));
    }

    SECTION("set_border accepts its own definition")
    {
        tib::editor_context context;
        context.set_border(&tib::c_light_border);
        context.set_border(context.get_border());
        REQUIRE(context.get_border() != nullptr);
        REQUIRE(!strcmp(context.get_border()->top, tib::c_light_border.top));
        REQUIRE(!strcmp(context.get_border()->left, tib::c_light_border.left));
    }

    SECTION("set_border replaces a different definition")
    {
        tib::editor_context context;
        context.set_border(&tib::c_light_border);

        tib::border_definition other = tib::c_light_border;
        other.top = "=";
        context.set_border(&other);
        REQUIRE(!strcmp(context.get_border()->top, "="));
    }

    SECTION("set_border clears an empty definition")
    {
        tib::editor_context context;
        context.set_border(&tib::c_light_border);

        tib::border_definition empty;
        context.set_border(&empty);
        REQUIRE(context.get_border() == nullptr);

        context.set_border(&tib::c_light_border);
        context.set_border(nullptr);
        REQUIRE(context.get_border() == nullptr);
    }

    SECTION("owned_border_definition copies and reassigns")
    {
        tib::owned_border_definition owned(tib::c_light_border);
        REQUIRE(owned.top != tib::c_light_border.top);
        REQUIRE(!strcmp(owned.top, tib::c_light_border.top));
        REQUIRE(owned.get_top_width() == 1);

        tib::owned_border_definition copy(owned);
        REQUIRE(copy.top != owned.top);
        REQUIRE(!strcmp(copy.top, owned.top));

        tib::border_definition other;
        other.left = "|";
        copy = other;
        REQUIRE(copy.top == nullptr);
        REQUIRE(copy.get_top_width() == 0);
        REQUIRE(!strcmp(copy.left, "|"));
        REQUIRE(copy.get_left_width() == 1);

        copy = owned;
        REQUIRE(!strcmp(copy.top, tib::c_light_border.top));

        copy = copy;
        REQUIRE(!strcmp(copy.top, tib::c_light_border.top));
    }
}

TEST_CASE("Abort command")
{
    SECTION("resets editor state")
    {
        tib::editor_context context;
        tib::border_definition border;
        border.left = "|";
        initialize_context(context, "abc", 2);
        context.set_border(&border);
        context.set_selection(0, 2);
        context.set_overwrite_mode(true);
        context.set_named_value("operation", "pending", false);
        context.set_numeric_argument(-12);
        context.set_last_command("dummy-command", dummy_command);

        invoke_command(context, "abort");

        REQUIRE(context.get_text() == "abc");
        REQUIRE(context.get_selection_state().get_anchor() == 0);
        REQUIRE(context.get_selection_state().get_caret() == 2);
        REQUIRE(context.get_overwrite_mode());
        REQUIRE(context.get_border() != nullptr);
        REQUIRE(context.get_border() != &border);
        REQUIRE(!strcmp(context.get_border()->left, "|"));
        REQUIRE(context.get_named_value("operation") == nullptr);
        REQUIRE(!context.has_numeric_argument());
        REQUIRE(!strcmp(context.get_last_command_name(), ""));
        REQUIRE(context.get_last_command_func() == nullptr);
    }

    SECTION("interrupts pending overwrite input")
    {
        tib::editor_context context;
        initialize_context(context, "ab", 0);
        context.set_overwrite_mode(true);
        context.insert_char(char(0xc2), true);

        invoke_command(context, "abort");
        context.insert_char(char(0xa2), true);
        REQUIRE(context.get_text() == "\xc2\xa2" "b");

        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "\xc2" "b");
    }
}

TEST_CASE("Commands honor numeric arguments")
{
    SECTION("Negative forward-char moves backward the requested count")
    {
        tib::editor_context context;
        initialize_context(context, "abcdef", 5);
        context.set_numeric_argument(-3);
        invoke_command(context, "forward-char");
        REQUIRE(context.get_caret() == 2);
    }

    SECTION("Negative forward-word moves backward the requested count")
    {
        tib::editor_context context;
        initialize_context(context, "one two three four", 18);
        context.set_numeric_argument(-2);
        invoke_command(context, "forward-word");
        REQUIRE(context.get_caret() == 8);
    }

    SECTION("Positive repeated deletion is one undo operation")
    {
        tib::editor_context context;
        initialize_context(context, "abcdef", 1);
        context.set_numeric_argument(3);
        invoke_command(context, "del-char-right");
        REQUIRE(context.get_text() == "aef");
        REQUIRE(context.get_caret() == 1);
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "abcdef");
        REQUIRE(context.get_caret() == 1);
    }

    SECTION("Negative repeated deletion inverts direction and is one undo operation")
    {
        tib::editor_context context;
        initialize_context(context, "abcdef", 5);
        context.set_numeric_argument(-3);
        invoke_command(context, "del-char-right");
        REQUIRE(context.get_text() == "abf");
        REQUIRE(context.get_caret() == 2);
        REQUIRE(context.undo());
        REQUIRE(context.get_text() == "abcdef");
        REQUIRE(context.get_caret() == 5);
    }
}

TEST_CASE("Select word command")
{
    SECTION("Selects the word containing the caret")
    {
        tib::editor_context context;
        initialize_context(context, "alpha beta", 2);
        const auto command = tib::editor_context::lookup_registered_command("select-word");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "select-word", nullptr) == 0);
        const auto& selection = context.get_selection_state();
        REQUIRE(selection.get_sel_begin() == 0);
        REQUIRE(selection.get_sel_end() == 5);
    }

    SECTION("Selects a Unicode word without splitting graphemes")
    {
        static const char text[] = "x \xc3\xa9" "e\xcc\x81" "y z";
        tib::editor_context context;
        initialize_context(context, text, 5);
        const auto command = tib::editor_context::lookup_registered_command("select-word");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "select-word", nullptr) == 0);
        const auto& selection = context.get_selection_state();
        REQUIRE(selection.get_sel_begin() == 2);
        REQUIRE(selection.get_sel_end() == 8);
    }

    SECTION("Selects the preceding word at end of input")
    {
        tib::editor_context context;
        initialize_context(context, "alpha beta", 10);
        const auto command = tib::editor_context::lookup_registered_command("select-word");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "select-word", nullptr) == 0);
        const auto& selection = context.get_selection_state();
        REQUIRE(selection.get_sel_begin() == 6);
        REQUIRE(selection.get_sel_end() == 10);
    }
}

TEST_CASE("Bigword commands")
{
    SECTION("Forward and backward bigword use whitespace boundaries")
    {
        tib::editor_context context;
        initialize_context(context, "one.two\tthree", 0);
        invoke_command(context, "forward-bigword");
        REQUIRE(context.get_caret() == 7);
        invoke_command(context, "forward-bigword");
        REQUIRE(context.get_caret() == 13);
        invoke_command(context, "backward-bigword");
        REQUIRE(context.get_caret() == 8);
        invoke_command(context, "backward-bigword");
        REQUIRE(context.get_caret() == 0);
    }

    SECTION("Delete bigword left includes punctuation")
    {
        tib::editor_context context;
        initialize_context(context, "one.two three", 7);
        invoke_command(context, "del-bigword-left");
        REQUIRE(context.get_text() == " three");
        REQUIRE(context.get_caret() == 0);
    }

    SECTION("Delete bigword right includes punctuation")
    {
        tib::editor_context context;
        initialize_context(context, "one.two three", 0);
        invoke_command(context, "del-bigword-right");
        REQUIRE(context.get_text() == " three");
        REQUIRE(context.get_caret() == 0);
    }

    SECTION("Select bigword includes punctuation")
    {
        tib::editor_context context;
        initialize_context(context, "one.two three", 4);
        invoke_command(context, "select-bigword");
        const auto& selection = context.get_selection_state();
        REQUIRE(selection.get_sel_begin() == 0);
        REQUIRE(selection.get_sel_end() == 7);
    }

    SECTION("Transpose bigwords treats punctuation as part of each bigword")
    {
        tib::editor_context context;
        initialize_context(context, "one.two three", 8);
        invoke_command(context, "transpose-bigwords");
        REQUIRE(context.get_text() == "three one.two");
        REQUIRE(context.get_caret() == 13);
    }
}

TEST_CASE("Case transform commands")
{
    SECTION("Upper case transforms the selection")
    {
        tib::editor_context context;
        initialize_context(context, "one mIxEd three", 9);
        context.set_selection(9, 4);
        invoke_command(context, "upper-case");
        REQUIRE(context.get_text() == "one MIXED three");
        REQUIRE(context.get_selection_state().get_anchor() == 9);
        REQUIRE(context.get_selection_state().get_caret() == 4);
        REQUIRE(context.get_selection_state().has_selection());
    }

    SECTION("Lower case transforms the selection")
    {
        tib::editor_context context;
        initialize_context(context, "one MIXED three", 4);
        context.set_selection(4, 9);
        invoke_command(context, "lower-case");
        REQUIRE(context.get_text() == "one mixed three");
        REQUIRE(context.get_selection_state().get_anchor() == 4);
        REQUIRE(context.get_selection_state().get_caret() == 9);
        REQUIRE(context.get_selection_state().has_selection());
    }

    SECTION("Capitalize transforms the selection to title case")
    {
        tib::editor_context context;
        initialize_context(context, "one mIxEd caSE three", 4);
        context.set_selection(4, 14);
        invoke_command(context, "capitalize");
        REQUIRE(context.get_text() == "one Mixed Case three");
        REQUIRE(context.get_selection_state().get_anchor() == 4);
        REQUIRE(context.get_selection_state().get_caret() == 14);
        REQUIRE(context.get_selection_state().has_selection());
    }

    SECTION("No selection transforms from the care to the end of the word")
    {
        tib::editor_context context;
        initialize_context(context, "one mIxxEd three", 7);
        invoke_command(context, "upper-case");
        REQUIRE(context.get_text() == "one mIxXED three");
        REQUIRE(context.get_selection_state().get_anchor() == 10);
        REQUIRE(context.get_selection_state().get_caret() == 10);
    }

    SECTION("No selection transforms the next word from whitespace")
    {
        tib::editor_context context;
        initialize_context(context, "one   MIXED three", 4);
        invoke_command(context, "lower-case");
        REQUIRE(context.get_text() == "one   mixed three");
        REQUIRE(context.get_selection_state().get_anchor() == 11);
        REQUIRE(context.get_selection_state().get_caret() == 11);
    }

    SECTION("No selection is no-op at end of input")
    {
        tib::editor_context context;
        initialize_context(context, "one mIXED", 9);
        invoke_command(context, "capitalize");
        REQUIRE(context.get_text() == "one mIXED");
        REQUIRE(context.get_selection_state().get_anchor() == 9);
        REQUIRE(context.get_selection_state().get_caret() == 9);
    }

    SECTION("Toggle case cycles through upper title and lower case")
    {
        tib::editor_context context;
        initialize_context(context, "mIxEd caSE", 0);

        context.set_selection(0, 10);
        invoke_command(context, "toggle-case");
        REQUIRE(context.get_text() == "MIXED CASE");
        REQUIRE(context.get_selection_state().get_anchor() == 0);
        REQUIRE(context.get_selection_state().get_caret() == 10);

        context.set_selection(10, 0);
        invoke_command(context, "toggle-case");
        REQUIRE(context.get_text() == "Mixed Case");
        REQUIRE(context.get_selection_state().get_anchor() == 10);
        REQUIRE(context.get_selection_state().get_caret() == 0);

        context.set_selection(0, 10);
        invoke_command(context, "toggle-case");
        REQUIRE(context.get_text() == "mixed case");
        REQUIRE(context.get_selection_state().get_anchor() == 0);
        REQUIRE(context.get_selection_state().get_caret() == 10);

        context.set_selection(10, 0);
        invoke_command(context, "toggle-case");
        REQUIRE(context.get_text() == "MIXED CASE");
        REQUIRE(context.get_selection_state().get_anchor() == 10);
        REQUIRE(context.get_selection_state().get_caret() == 0);
    }

    SECTION("A case transform is one undo operation")
    {
        tib::editor_context context;
        initialize_context(context, "one mIXED three", 6);
        invoke_command(context, "capitalize");
        REQUIRE(context.get_text() == "one mIXed three");
        context.undo();
        REQUIRE(context.get_text() == "one mIXED three");
        REQUIRE(context.get_selection_state().get_anchor() == 6);
        REQUIRE(context.get_selection_state().get_caret() == 6);
    }
}

TEST_CASE("Screen line cursor column continuation")
{
    static const char input_bytes[] = "\x1b[B\x1b[1;2B"; // Down, Shift-Down.
    test_input_stream stream(input_bytes);

    auto context = std::make_shared<tib::editor_context>();
    context->set_max_width(10);
    context->set_max_height(3);
    context->set_variable_height(true);
    initialize_context(*context, "abcdefgh\nxy\nabcdefgh", 7);
    context->add_bindings(tib::make_default_key_table(), tib::binding_policy::exclusive);

    tib::binding_resolver resolver;
    resolver.add_target(context);

    while (tib::term_in_available())
    {
        context->display();
        const int32_t c = tib::term_in();
        REQUIRE(c >= 0);
        auto resolved = resolver.step(uint8_t(c));
        if (!resolved.more())
            REQUIRE(resolved.dispatch());
    }

    REQUIRE(stream.empty());
    REQUIRE(context->get_last_command_func() == tib::cua_screen_line_down);
    REQUIRE(context->get_selection_state().get_anchor() == 11);
    REQUIRE(context->get_selection_state().get_caret() == 19);
}

TEST_CASE("Transpose chars command")
{
    SECTION("Swaps the grapheme at the caret with the preceding grapheme")
    {
        tib::editor_context context;
        initialize_context(context, "abcd", 2);
        const auto command = tib::editor_context::lookup_registered_command("transpose-chars");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "transpose-chars", nullptr) == 0);
        REQUIRE(context.get_text() == "acbd");
        REQUIRE(context.get_caret() == 3);
    }

    SECTION("Swaps two graphemes before the caret at end of input")
    {
        tib::editor_context context;
        initialize_context(context, "abcd", 4);
        const auto command = tib::editor_context::lookup_registered_command("transpose-chars");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "transpose-chars", nullptr) == 0);
        REQUIRE(context.get_text() == "abdc");
        REQUIRE(context.get_caret() == 4);
    }

    SECTION("Treats a combining sequence as one grapheme")
    {
        static const char text[] = "a" "e\xcc\x81" "b";
        tib::editor_context context;
        initialize_context(context, text, 4);
        const auto command = tib::editor_context::lookup_registered_command("transpose-chars");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "transpose-chars", nullptr) == 0);
        REQUIRE(context.get_text() == "ab" "e\xcc\x81");
        REQUIRE(context.get_caret() == 5);
    }

    SECTION("Does nothing without two graphemes")
    {
        tib::editor_context context;
        initialize_context(context, "a", 1);
        const auto command = tib::editor_context::lookup_registered_command("transpose-chars");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "transpose-chars", nullptr) == 0);
        REQUIRE(context.get_text() == "a");
        REQUIRE(context.get_caret() == 1);
    }
}

TEST_CASE("Transpose words command")
{
    SECTION("Swaps the previous word with a word beginning at the caret")
    {
        tib::editor_context context;
        initialize_context(context, "one two three", 4);
        const auto command = tib::editor_context::lookup_registered_command("transpose-words");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "transpose-words", nullptr) == 0);
        REQUIRE(context.get_text() == "two one three");
        REQUIRE(context.get_caret() == 7);
    }

    SECTION("Swaps the words on either side of the caret")
    {
        tib::editor_context context;
        initialize_context(context, "one,  two three", 4);
        const auto command = tib::editor_context::lookup_registered_command("transpose-words");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "transpose-words", nullptr) == 0);
        REQUIRE(context.get_text() == "two,  one three");
        REQUIRE(context.get_caret() == 9);
    }

    SECTION("Swaps the surrounding words at the end of a word")
    {
        tib::editor_context context;
        initialize_context(context, "one two three", 3);
        const auto command = tib::editor_context::lookup_registered_command("transpose-words");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "transpose-words", nullptr) == 0);
        REQUIRE(context.get_text() == "two one three");
        REQUIRE(context.get_caret() == 7);
    }

    SECTION("Swaps the preceding word with the word containing the caret")
    {
        tib::editor_context context;
        initialize_context(context, "one,  two three", 7);
        const auto command = tib::editor_context::lookup_registered_command("transpose-words");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "transpose-words", nullptr) == 0);
        REQUIRE(context.get_text() == "two,  one three");
        REQUIRE(context.get_caret() == 9);
    }

    SECTION("Does nothing at the beginning of the first word")
    {
        tib::editor_context context;
        initialize_context(context, "one,  two three", 0);
        const auto command = tib::editor_context::lookup_registered_command("transpose-words");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "transpose-words", nullptr) == 0);
        REQUIRE(context.get_text() == "one,  two three");
        REQUIRE(context.get_caret() == 0);
    }

    SECTION("Swaps the two preceding words at end of input")
    {
        tib::editor_context context;
        initialize_context(context, "one two three", 13);
        const auto command = tib::editor_context::lookup_registered_command("transpose-words");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "transpose-words", nullptr) == 0);
        REQUIRE(context.get_text() == "one three two");
        REQUIRE(context.get_caret() == 13);
    }

    SECTION("Uses the last word and its predecessor when no word follows")
    {
        tib::editor_context context;
        initialize_context(context, "one two three", 10);
        const auto command = tib::editor_context::lookup_registered_command("transpose-words");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "transpose-words", nullptr) == 0);
        REQUIRE(context.get_text() == "one three two");
        REQUIRE(context.get_caret() == 13);
    }

    SECTION("Swaps the previous word with the last word beginning at the caret")
    {
        tib::editor_context context;
        initialize_context(context, "one two three", 8);
        const auto command = tib::editor_context::lookup_registered_command("transpose-words");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "transpose-words", nullptr) == 0);
        REQUIRE(context.get_text() == "one three two");
        REQUIRE(context.get_caret() == 13);
    }

    SECTION("Does nothing without a word before leading separators")
    {
        tib::editor_context context;
        initialize_context(context, "  one two", 0);
        const auto command = tib::editor_context::lookup_registered_command("transpose-words");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "transpose-words", nullptr) == 0);
        REQUIRE(context.get_text() == "  one two");
        REQUIRE(context.get_caret() == 0);
    }

    SECTION("Swap the preceding words after trailing separators")
    {
        tib::editor_context context;
        initialize_context(context, "one$two,,", 9);
        const auto command = tib::editor_context::lookup_registered_command("transpose-words");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "transpose-words", nullptr) == 0);
        REQUIRE(context.get_text() == "two$one,,");
        REQUIRE(context.get_caret() == 7);
    }

    SECTION("Swaps the preceding words from within trailing separators")
    {
        tib::editor_context context;
        initialize_context(context, "one two  ", 8);
        const auto command = tib::editor_context::lookup_registered_command("transpose-words");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "transpose-words", nullptr) == 0);
        REQUIRE(context.get_text() == "two one  ");
        REQUIRE(context.get_caret() == 7);
    }

    SECTION("Treats Unicode graphemes as word characters")
    {
        static const char text[] = "a" "e\xcc\x81" " \xc3\xa9" "b";
        tib::editor_context context;
        initialize_context(context, text, 6);
        const auto command = tib::editor_context::lookup_registered_command("transpose-words");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "transpose-words", nullptr) == 0);
        REQUIRE(context.get_text() == "\xc3\xa9" "b a" "e\xcc\x81");
        REQUIRE(context.get_caret() == 8);
    }

    SECTION("Does nothing without two words")
    {
        tib::editor_context context;
        initialize_context(context, "one", 3);
        const auto command = tib::editor_context::lookup_registered_command("transpose-words");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "transpose-words", nullptr) == 0);
        REQUIRE(context.get_text() == "one");
        REQUIRE(context.get_caret() == 3);
    }

    SECTION("Does nothing without any words")
    {
        tib::editor_context context;
        initialize_context(context, "  , ", 2);
        const auto command = tib::editor_context::lookup_registered_command("transpose-words");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "transpose-words", nullptr) == 0);
        REQUIRE(context.get_text() == "  , ");
        REQUIRE(context.get_caret() == 2);
    }

    SECTION("Uses the caret end of a selection and clears the selection")
    {
        tib::editor_context context;
        initialize_context(context, "one two three", 5);
        context.set_selection(0, 5);
        const auto command = tib::editor_context::lookup_registered_command("transpose-words");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "transpose-words", nullptr) == 0);
        REQUIRE(context.get_text() == "two one three");
        REQUIRE(context.get_caret() == 7);
        REQUIRE(!context.get_selection_state().has_selection());
    }

    SECTION("Undo restores a transpose as one operation")
    {
        tib::editor_context context;
        initialize_context(context, "one two", 4);
        const auto command = tib::editor_context::lookup_registered_command("transpose-words");
        REQUIRE(command != nullptr);
        REQUIRE(command(context, 0, "transpose-words", nullptr) == 0);
        context.undo();
        REQUIRE(context.get_text() == "one two");
        REQUIRE(context.get_caret() == 4);
    }
}

TEST_CASE("Named value pinning")
{
    tib::editor_context context;
    context.initialize("abc");

    SECTION("pinned values expire and unpinned values survive edits")
    {
        context.set_named_value("text", "pending", true);
        context.set_named_value_int("number", 42, true);
        context.set_named_value("persistent", "saved", false);
        context.set_named_value_int("persistent-number", 7, false);
        REQUIRE(!strcmp(context.get_named_value("text"), "pending"));
        REQUIRE(context.get_named_value_int("number") == 42);
        context.insert_char('d');
        REQUIRE(context.get_named_value("text") == nullptr);
        REQUIRE(context.get_named_value_int("number", -1) == -1);
        REQUIRE(!strcmp(context.get_named_value("persistent"), "saved"));
        REQUIRE(context.get_named_value_int("persistent-number") == 7);
    }

    SECTION("setters replace stale values and replace their pins")
    {
        context.set_named_value("text", "old", true);
        context.set_named_value_int("number", 1, true);
        context.inc_change_counter();
        context.set_named_value("text", "new", true);
        context.set_named_value_int("number", 2, true);
        REQUIRE(!strcmp(context.get_named_value("text"), "new"));
        REQUIRE(context.get_named_value_int("number") == 2);
        context.inc_change_counter();
        REQUIRE(context.get_named_value("text") == nullptr);
        REQUIRE(context.get_named_value_int("number", -1) == -1);
        context.set_named_value("text", "unpinned", false);
        context.set_named_value_int("number", 3, false);
        context.inc_change_counter();
        REQUIRE(!strcmp(context.get_named_value("text"), "unpinned"));
        REQUIRE(context.get_named_value_int("number") == 3);
        context.set_named_value("text", "pinned", true);
        context.set_named_value_int("number", 4, true);
        context.inc_change_counter();
        REQUIRE(context.get_named_value("text") == nullptr);
        REQUIRE(context.get_named_value_int("number", -1) == -1);
        context.clear_named_value("text");
        context.clear_named_value("number");
        REQUIRE(context.get_named_value("text") == nullptr);
        REQUIRE(context.get_named_value_int("number", -1) == -1);
    }
}

static int32_t dispatch_mouse(tib::editor_context& context, uint32_t button,
                              char key, uint32_t x, uint32_t y=1)
{
    tib::resolved_binding resolved;
    resolved.params.resize(3);
    resolved.params[0].printf("%u", button);
    resolved.params[1].printf("%u", x);
    resolved.params[2].printf("%u", y);
    tib::cstring sequence;
    sequence.printf("\x1b[<%u;%u;%u%c", button, x, y, key);
    const auto binding = tib::binding_target_func("mouse-input");
    return context.dispatch(sequence, key, &binding, &resolved);
}

TEST_CASE("Mouse state pinning")
{
    tib::editor_context context;
    context.initialize("one two three");
    context.set_max_width(20);
    context.set_origin(1, 1);
    context.display();

    SECTION("drag requires an accepted press and stops at release")
    {
        REQUIRE(dispatch_mouse(context, 32, 'M', 6) == 0);
        REQUIRE(!context.get_selection_state().has_selection());
        REQUIRE(dispatch_mouse(context, 0, 'M', 2) == 0);
        REQUIRE(dispatch_mouse(context, 32, 'M', 6) == 0);
        REQUIRE(context.get_selection_state().get_anchor() == 1);
        REQUIRE(context.get_caret() == 6);
        REQUIRE(dispatch_mouse(context, 0, 'm', 6) == -1);
        REQUIRE(dispatch_mouse(context, 32, 'M', 8) == 0);
        REQUIRE(context.get_caret() == 6);
        REQUIRE(dispatch_mouse(context, 0, 'M', 9) == 0);
        REQUIRE(dispatch_mouse(context, 32, 'M', 11) == 0);
        REQUIRE(context.get_selection_state().get_anchor() == 8);
        REQUIRE(context.get_caret() == 11);
        REQUIRE(dispatch_mouse(context, 0, 'M', 30) == -1);
        REQUIRE(dispatch_mouse(context, 32, 'M', 12) == 0);
        REQUIRE(context.get_caret() == 11);
    }

    SECTION("buffer edits invalidate a held press")
    {
        REQUIRE(dispatch_mouse(context, 0, 'M', 2) == 0);
        context.insert_char('x');
        context.display();
        const auto caret = context.get_caret();
        REQUIRE(dispatch_mouse(context, 32, 'M', 6) == 0);
        REQUIRE(context.get_caret() == caret);
        REQUIRE(!context.get_selection_state().has_selection());
        REQUIRE(dispatch_mouse(context, 0, 'M', 4) == 0);
        REQUIRE(dispatch_mouse(context, 32, 'M', 6) == 0);
        REQUIRE(context.get_selection_state().get_anchor() == 3);
        REQUIRE(context.get_caret() == 6);
    }

    SECTION("double clicks and word drags continue only on the same baseline")
    {
        REQUIRE(dispatch_mouse(context, 0, 'M', 2) == 0);
        REQUIRE(dispatch_mouse(context, 0, 'm', 2) == -1);
        REQUIRE(dispatch_mouse(context, 0, 'M', 2) == 0);
        REQUIRE(context.get_selection_state().get_sel_begin() == 0);
        REQUIRE(context.get_selection_state().get_sel_end() == 3);
        REQUIRE(dispatch_mouse(context, 32, 'M', 6) == 0);
        REQUIRE(context.get_selection_state().get_sel_begin() == 0);
        REQUIRE(context.get_selection_state().get_sel_end() == 7);
        context.inc_change_counter();
        REQUIRE(dispatch_mouse(context, 0, 'M', 2) == 0);
        REQUIRE(!context.get_selection_state().has_selection());
        REQUIRE(context.get_caret() == 1);
    }

    SECTION("triple clicks select all and dragging keeps all selected")
    {
        REQUIRE(dispatch_mouse(context, 0, 'M', 6) == 0);
        REQUIRE(dispatch_mouse(context, 0, 'M', 6) == 0);
        REQUIRE(context.get_selection_state().get_sel_begin() == 4);
        REQUIRE(context.get_selection_state().get_sel_end() == 7);
        REQUIRE(dispatch_mouse(context, 0, 'M', 6) == 0);
        REQUIRE(context.get_selection_state().get_sel_begin() == 0);
        REQUIRE(context.get_selection_state().get_sel_end() == 13);
        REQUIRE(dispatch_mouse(context, 32, 'M', 2) == 0);
        REQUIRE(context.get_selection_state().get_sel_begin() == 0);
        REQUIRE(context.get_selection_state().get_sel_end() == 13);

        // A fourth click starts over.
        REQUIRE(dispatch_mouse(context, 0, 'M', 6) == 0);
        REQUIRE(!context.get_selection_state().has_selection());
        REQUIRE(context.get_caret() == 5);
    }
}

TEST_CASE("Cursor column pinning")
{
    tib::editor_context context;
    context.set_max_width(10);
    context.set_max_height(4);
    context.set_variable_height(true);
    initialize_context(context, "abcdefgh\nxy\nabcdefgh\nabcdefgh", 7);
    context.set_origin(1, 1);
    context.display();

    SECTION("keyboard continuation captures a new column after the baseline changes")
    {
        dispatch_macro_command(context, "\x1b[B", "screen-line-down");
        REQUIRE(context.get_caret() == 11);
        context.display();
        const auto column = context.get_relative_cursor().x;
        context.inc_change_counter();
        dispatch_macro_command(context, "\x1b[B", "screen-line-down");
        REQUIRE(context.get_caret() == 12 + column);
    }

    SECTION("wheel continuation captures a new column after the baseline changes")
    {
        REQUIRE(dispatch_mouse(context, 65, 'M', 1) == 0);
        context.set_caret(13);
        context.display();
        const auto column = context.get_relative_cursor().x;
        context.inc_change_counter();
        REQUIRE(dispatch_mouse(context, 65, 'M', 1) == 0);
        REQUIRE(context.get_named_value_int("cursor_column_continuation", -1) == column);
    }
}

struct contextual_test_state : tib::contextual_mode
{
    int32_t value = 0;
};

// These test commands use host-owned, strongly typed storage.  The mode
// framework does not select or retain a command's state on its behalf.
static contextual_test_state* s_increment_state = nullptr;
static contextual_test_state* s_complete_state = nullptr;

static int32_t contextual_increment(tib::editor_context&, int32_t key, const char*, const tib::resolved_binding*)
{
    REQUIRE(s_increment_state != nullptr);
    s_increment_state->value += key;
    return 0;
}

static int32_t contextual_complete_and_forward(tib::editor_context& ctx, int32_t, const char* name, const tib::resolved_binding*)
{
    auto* state = s_complete_state;
    REQUIRE(state != nullptr);
    const auto handle = state->get_handle();
    ctx.end_mode(handle, false);
    REQUIRE(!handle);
    const auto target = tib::binding_target_func(name);
    REQUIRE(ctx.dispatch("", 7, &target, nullptr) == 0);
    state->value = 100;
    return 0;
}

template<class T = tib::contextual_mode, class... Args>
static std::shared_ptr<T> make_contextual_test_mode(Args&&... args)
{
    auto table = std::make_shared<tib::key_table>();
    table->add("x", tib::binding_target_func("test-contextual-command"));
    auto tables = std::make_shared<tib::key_table_list>();
    tables->push_back(table);
    auto mode = std::make_shared<T>(std::forward<Args>(args)...);
    mode->bindings = tables;
    mode->policy = tib::binding_policy::exclusive;
    return mode;
}

struct observed_mode_state : tib::contextual_mode
{
    const char* label = "";
    std::vector<tib::cstring>* events = nullptr;
    const std::vector<tib::binding_handle>* detached = nullptr;
    int calls = 0;
    bool canceled = false;

    void on_end(tib::editor_context&, bool was_canceled) override
    {
        REQUIRE(!get_handle());
        if (detached)
            for (const auto& binding : *detached)
                REQUIRE(!binding);
        ++calls;
        canceled = was_canceled;
        if (events)
        {
            tib::cstring event(label);
            event.append(was_canceled ? "-cancel" : "-complete");
            events->push_back(std::move(event));
        }
    }
};

TEST_CASE("Contextual command registrations")
{
    auto context = std::make_shared<tib::editor_context>();
    auto other = std::make_shared<tib::editor_context>();
    context->initialize();
    other->initialize();
    tib::editor_context::register_command("test-contextual-command", dummy_command);
    static const tib::editor_command increment[] = {
        { "test-contextual-command", contextual_increment },
    };
    static const tib::editor_command complete[] = {
        { "test-contextual-command", contextual_complete_and_forward },
    };
    auto outer_state = make_contextual_test_mode<contextual_test_state>();
    tib::rollback<contextual_test_state*> rb_increment(s_increment_state, outer_state.get());
    auto outer = outer_state;
    outer->set_commands(increment);
    REQUIRE(context->add_mode(outer, "outer"));
    auto inner_state = make_contextual_test_mode<contextual_test_state>();
    tib::rollback<contextual_test_state*> rb_complete(s_complete_state, inner_state.get());
    auto inner = inner_state;
    inner->set_commands(complete);
    REQUIRE(context->add_mode(inner, "inner"));
    REQUIRE(context->find_available_command("TEST-CONTEXTUAL-COMMAND") == contextual_complete_and_forward);
    REQUIRE(other->find_available_command("test-contextual-command") == dummy_command);
    REQUIRE(tib::editor_context::lookup_registered_command("test-contextual-command") == dummy_command);
    const auto binding = tib::binding_target_func("test-contextual-command");
    REQUIRE(context->dispatch("", 1, &binding, nullptr) == 0);
    REQUIRE(inner_state->value == 100);
    REQUIRE(!inner_state->get_handle());
    REQUIRE(outer_state->value == 7);
    REQUIRE(outer_state->get_handle());
    REQUIRE(context->find_available_command("test-contextual-command") == contextual_increment);
    auto outer_handle = outer_state->get_handle();
    outer_handle.remove();
    REQUIRE(context->find_available_command("test-contextual-command") == dummy_command);
}

struct fallback_mode_state : observed_mode_state
{
    int fallbacks = 0;
    bool use_default = true;
    bool complete = false;

    void on_fallback(tib::editor_context& ctx) override
    {
        REQUIRE(get_handle());
        ++fallbacks;
        if (use_default)
            observed_mode_state::on_fallback(ctx);
        else if (complete)
            ctx.end_mode(get_handle(), false);
    }
};

struct fallback_callbacks : tib::editor_callbacks
{
    void do_display(tib::editor_context&) override {}
    void on_binding_fallback(tib::editor_context&, const tib::binding_handle& handle_crossed) override
    {
        fallbacks.push_back(handle_crossed);
    }

    std::vector<tib::binding_handle> fallbacks;
};

TEST_CASE("Contextual mode fallback")
{
    auto context = std::make_shared<tib::editor_context>();
    context->initialize();
    fallback_callbacks callbacks;
    context->set_callbacks(&callbacks);
    tib::editor_context::register_command("test-contextual-command", dummy_command);
    context->add_bindings(tib::make_default_key_table(true));

    auto mode = make_contextual_test_mode<fallback_mode_state>();
    mode->policy = tib::binding_policy::fallback;

    tib::binding_resolver resolver;
    resolver.add_target(context);

    SECTION("A bound key does not cross the mode")
    {
        REQUIRE(context->add_mode(mode, "fallback"));
        auto resolved = resolver.step('x');
        REQUIRE(resolved.is_func_name("test-contextual-command"));
        REQUIRE(resolved.dispatch());
        REQUIRE(mode->fallbacks == 0);
        REQUIRE(mode->get_handle());
    }

    SECTION("The default cancels the mode")
    {
        REQUIRE(context->add_mode(mode, "fallback"));
        auto resolved = resolver.step('a');
        REQUIRE(resolved.is_func_name("self-insert"));
        REQUIRE(resolved.dispatch());
        REQUIRE(mode->fallbacks == 1);
        REQUIRE(mode->calls == 1);
        REQUIRE(mode->canceled);
        REQUIRE(!mode->get_handle());
        REQUIRE(context->get_text() == "a");
        REQUIRE(callbacks.fallbacks.empty());
    }

    SECTION("An override can complete the mode")
    {
        mode->use_default = false;
        mode->complete = true;
        REQUIRE(context->add_mode(mode, "fallback"));
        auto resolved = resolver.step('a');
        REQUIRE(resolved.dispatch());
        REQUIRE(mode->fallbacks == 1);
        REQUIRE(mode->calls == 1);
        REQUIRE(!mode->canceled);
        REQUIRE(!mode->get_handle());
    }

    SECTION("An override can keep the mode active")
    {
        mode->use_default = false;
        REQUIRE(context->add_mode(mode, "fallback"));
        auto resolved = resolver.step('a');
        REQUIRE(resolved.dispatch());
        REQUIRE(mode->fallbacks == 1);
        REQUIRE(mode->calls == 0);
        REQUIRE(mode->get_handle());
        resolved = resolver.step('b');
        REQUIRE(resolved.dispatch());
        REQUIRE(mode->fallbacks == 2);
        REQUIRE(context->get_text() == "ab");
    }

    SECTION("Bindings without a mode still reach the callbacks")
    {
        auto table = std::make_shared<tib::key_table>();
        table->add("x", tib::binding_target_func("test-contextual-command"));
        const auto raw = context->add_bindings(table, tib::binding_policy::fallback);
        auto resolved = resolver.step('a');
        REQUIRE(resolved.dispatch());
        REQUIRE(callbacks.fallbacks.size() == 1);
        REQUIRE(callbacks.fallbacks[0] == raw);
    }

    context->set_callbacks(nullptr);
}

TEST_CASE("Scoped mode ending cancels inner modes before ending the named mode")
{
    auto context = std::make_shared<tib::editor_context>();
    context->initialize("original");
    const auto plain = context->add_bindings(tib::make_default_key_table());
    std::vector<tib::cstring> events;
    std::vector<tib::binding_handle> detached;
    std::shared_ptr<observed_mode_state> states[3];
    const char* labels[] = { "outer", "middle", "inner" };
    for (size_t i = 0; i < 3; ++i)
    {
        states[i] = make_contextual_test_mode<observed_mode_state>();
        states[i]->label = labels[i];
        states[i]->events = &events;
        states[i]->detached = &detached;
        auto mode = states[i];
        REQUIRE(context->add_mode(mode, labels[i]));
        REQUIRE(states[i]->get_handle());
    }
    const auto outer = states[0]->get_handle();
    const auto middle = states[1]->get_handle();
    const auto inner = states[2]->get_handle();
    detached = { outer, middle, inner };

    SECTION("Outer completion cancels unfinished inner scopes")
    {
        context->end_mode(outer, false);
        REQUIRE(events.size() == 3);
        REQUIRE(events[0] == "inner-cancel");
        REQUIRE(events[1] == "middle-cancel");
        REQUIRE(events[2] == "outer-complete");
    }
    SECTION("Middle completion preserves the outer scope")
    {
        detached = { middle, inner };
        context->end_mode(middle, false);
        REQUIRE(outer);
        REQUIRE(events.size() == 2);
        REQUIRE(events[0] == "inner-cancel");
        REQUIRE(events[1] == "middle-complete");
    }
    SECTION("Inner completion preserves both outer scopes")
    {
        detached = { inner };
        context->end_mode(inner, false);
        REQUIRE(outer);
        REQUIRE(middle);
        REQUIRE(events.size() == 1);
        REQUIRE(events[0] == "inner-complete");
    }
    SECTION("Binding removal cancels the named scope and its inner scopes")
    {
        auto handle = outer;
        handle.remove();
        REQUIRE(events.size() == 3);
        REQUIRE(events[0] == "inner-cancel");
        REQUIRE(events[1] == "middle-cancel");
        REQUIRE(events[2] == "outer-cancel");
    }
    SECTION("Cancel-inner preserves the named scope")
    {
        detached = { middle, inner };
        context->cancel_inner_modes(outer);
        REQUIRE(outer);
        REQUIRE(events.size() == 2);
        REQUIRE(events[0] == "inner-cancel");
        REQUIRE(events[1] == "middle-cancel");
    }
    SECTION("Cancel-all detaches everything before on_end")
    {
        context->cancel_modes();
        REQUIRE(events.size() == 3);
    }
    SECTION("Clearing all bindings detaches contextual registrations as a set")
    {
        context->clear_all_bindings();
        REQUIRE(events.size() == 3);
        REQUIRE(!plain);
        for (const auto& state : states)
            REQUIRE(state->calls == 1);
        return;
    }
    SECTION("Reset preserves ordinary bindings")
    {
        context->reset_state();
        REQUIRE(events.size() == 3);
    }
    SECTION("Initialization cancels modes before replacing text")
    {
        context->initialize("replacement");
        REQUIRE(events.size() == 3);
        REQUIRE(context->get_text() == "replacement");
    }
    SECTION("Input completion cancels contextual modes")
    {
        context->set_done();
        REQUIRE(context->is_done());
        REQUIRE(events.size() == 3);
    }
    SECTION("Text transfer cancels contextual modes")
    {
        tib::cstring text;
        context->transfer_text(text);
        REQUIRE(events.size() == 3);
        REQUIRE(text == "original");
    }

    // Finish any scopes intentionally left active by the selected section.
    detached.clear();
    context->end_mode(outer, false);
    context->end_mode(middle, false);
    context->end_mode(inner, false);
    for (const auto& state : states)
    {
        REQUIRE(!state->get_handle());
        REQUIRE(state->calls == 1);
    }
    REQUIRE(plain);
    REQUIRE(context->get_bindings().size() == 1);
}

struct resource_mode_state : tib::contextual_mode
{
    resource_mode_state(int& ends, int& destroyed, bool& canceled)
        : ends(ends), destroyed(destroyed), expected_canceled(canceled) {}
    ~resource_mode_state() override { ++destroyed; }
    void on_end(tib::editor_context&, bool canceled) override
    {
        REQUIRE(!get_handle());
        REQUIRE(destroyed == 0);
        REQUIRE(canceled == expected_canceled);
        ++ends;
    }
    int& ends;
    int& destroyed;
    bool& expected_canceled;
};

static std::weak_ptr<resource_mode_state> s_resource_state;

static int32_t finish_mode_and_use_state(tib::editor_context& ctx, int32_t, const char*, const tib::resolved_binding*)
{
    auto state = s_resource_state.lock();
    REQUIRE(state != nullptr);
    std::weak_ptr<resource_mode_state> weak = state;
    ctx.end_mode(state->get_handle(), false);
    REQUIRE(!weak.expired());
    REQUIRE(state->ends == 1);
    state.reset();
    REQUIRE(weak.expired()); // Only the command retained the state after ending.
    return 0;
}

TEST_CASE("Typed mode state outlives its registration when retained")
{
    auto context = std::make_shared<tib::editor_context>();
    context->initialize();
    int ends = 0, destroyed = 0;
    bool canceled = false;
    auto state = make_contextual_test_mode<resource_mode_state>(ends, destroyed, canceled);
    std::weak_ptr<resource_mode_state> weak = state;
    s_resource_state = state;
    MAKE_CLEANUP([]() { s_resource_state.reset(); });
    auto mode = state;
    static const tib::editor_command commands[] = {
        { "test-contextual-command", finish_mode_and_use_state },
    };
    mode->set_commands(commands);
    REQUIRE(context->add_mode(mode, "resources"));
    auto handle = state->get_handle();
    mode.reset();
    state.reset();

    SECTION("Completion")
    {
        context->end_mode(handle, false);
    }
    SECTION("Cancellation")
    {
        canceled = true;
        handle.remove();
    }
    SECTION("External state ownership survives cancellation")
    {
        auto retained = weak.lock();
        canceled = true;
        handle.remove();
        REQUIRE(ends == 1);
        REQUIRE(destroyed == 0);
        retained.reset();
    }
    SECTION("A running command retains state without retaining the registration")
    {
        tib::binding_resolver resolver;
        resolver.add_target(context);
        auto resolved = resolver.step('x');
        REQUIRE(resolved.dispatch());
    }
    REQUIRE(ends == 1);
    REQUIRE(destroyed == 1);
    REQUIRE(weak.expired());
    context->end_mode(handle, false);
    REQUIRE(ends == 1);
}

TEST_CASE("A mode object has one active registration and can be reused across editors")
{
    auto first = std::make_shared<tib::editor_context>();
    auto second = std::make_shared<tib::editor_context>();
    auto mode = make_contextual_test_mode<observed_mode_state>();
    const auto initial = first->add_mode(mode, "first");
    REQUIRE(initial);
    REQUIRE(mode->get_handle() == initial);
    REQUIRE(!first->add_mode(mode, "duplicate"));
    REQUIRE(!second->add_mode(mode, "other-editor"));
    REQUIRE(mode->get_handle() == initial);
    REQUIRE(first->get_bindings().size() == 1);
    REQUIRE(second->get_bindings().empty());
    REQUIRE(mode->calls == 0);

    first->end_mode(mode->get_handle(), false);
    REQUIRE(mode->calls == 1);
    REQUIRE(!mode->canceled);
    REQUIRE(!mode->get_handle());
    const auto next = second->add_mode(mode, "second");
    REQUIRE(next);
    REQUIRE(next != initial);
    first->end_mode(initial, true);
    REQUIRE(mode->calls == 1);
    REQUIRE(mode->get_handle() == next);
    second->end_mode(mode->get_handle(), true);
    REQUIRE(mode->calls == 2);
    REQUIRE(mode->canceled);
    REQUIRE(!mode->get_handle());
}

TEST_CASE("Contextual mode nesting is limited to ten scopes")
{
    auto context = std::make_shared<tib::editor_context>();
    context->initialize("original");
    std::vector<tib::binding_handle> handles;
    for (int i = 0; i < 10; ++i)
    {
        handles.push_back(context->add_mode(make_contextual_test_mode(), "scope"));
        REQUIRE(handles.back());
    }
    auto rejected = make_contextual_test_mode<observed_mode_state>();
    auto mode = rejected;
    REQUIRE(!context->add_mode(mode, "too-deep"));
    REQUIRE(rejected->calls == 0);
    REQUIRE(context->get_bindings().size() == 10);
    auto request = std::make_shared<counted_parameter_request>();
    request->initial_text = "parameter";
    REQUIRE(!context->start_read_parameter(request));
    REQUIRE(!context->is_read_parameter());
    REQUIRE(context->get_text() == "original");
    REQUIRE(request->calls == 0);

    context->cancel_inner_modes(handles.front());
    REQUIRE(handles.front());
    for (size_t i = 1; i < handles.size(); ++i)
        REQUIRE(!handles[i]);
    REQUIRE(context->get_bindings().size() == 1);
    for (int i = 1; i < 10; ++i)
        REQUIRE(context->add_mode(make_contextual_test_mode(), "replacement"));
    REQUIRE(!context->add_mode(make_contextual_test_mode(), "too-deep"));
    context->cancel_modes();
    REQUIRE(context->get_bindings().empty());
    REQUIRE(rejected->calls == 0);
}

TEST_CASE("Contextual mode names are optional debug information")
{
    auto context = std::make_shared<tib::editor_context>();
    auto unnamed = make_contextual_test_mode();
    const auto first = context->add_mode(unnamed, nullptr);
    REQUIRE(first);
    auto empty_name = make_contextual_test_mode();
    const auto second = context->add_mode(empty_name, "");
    REQUIRE(second);
    context->cancel_modes();
    REQUIRE(!first);
    REQUIRE(!second);
}

TEST_CASE("Contextual modes are reported by count_modes")
{
    auto context = std::make_shared<tib::editor_context>();
    REQUIRE(context->count_modes() == 0);

    const auto outer = context->add_mode(make_contextual_test_mode(), "outer");
    REQUIRE(outer);
    REQUIRE(context->count_modes() == 1);
    const auto inner = context->add_mode(make_contextual_test_mode(), "inner");
    REQUIRE(inner);
    REQUIRE(context->count_modes() == 2);
    context->end_mode(inner, false);
    REQUIRE(context->count_modes() == 1);
    context->end_mode(outer, true);
    REQUIRE(context->count_modes() == 0);

    const auto quoted = context->start_quoted_insert();
    REQUIRE(quoted);
    REQUIRE(context->count_modes() == 1);
    context->cancel_modes();
    REQUIRE(context->count_modes() == 0);

    auto request = std::make_shared<tib::parameter_request>();
    REQUIRE(context->start_read_parameter(request));
    REQUIRE(context->count_modes() == 1);
    context->cancel_read_parameter();
    REQUIRE(context->count_modes() == 0);
}

TEST_CASE("Contextual modes require supplied binding tables")
{
    auto context = std::make_shared<tib::editor_context>();
    context->initialize();
    auto mode = std::make_shared<tib::contextual_mode>();
    REQUIRE(!context->add_mode(mode, "no-tables"));
    auto tables = std::make_shared<tib::key_table_list>();
    mode->bindings = tables;
    REQUIRE(!context->add_mode(mode, "empty-list"));
    tables->push_back(nullptr);
    REQUIRE(!context->add_mode(mode, "null-table"));
    REQUIRE(context->get_bindings().empty());
}

TEST_CASE("Parameter reading ends inner captures through the scoped mode lifecycle")
{
    struct request_type : tib::parameter_request
    {
        tib::binding_handle outside;
        tib::binding_handle quote;
        std::shared_ptr<observed_mode_state> capture;
        bool notified = false;
        bool expected_canceled = true;
        void on_end(tib::editor_context& ctx, bool canceled) override
        {
            parameter_request::on_end(ctx, canceled);
            REQUIRE(canceled == expected_canceled);
            REQUIRE(!ctx.is_read_parameter());
            REQUIRE(ctx.get_text() == "original");
            REQUIRE(!quote);
            REQUIRE(!capture->get_handle());
            REQUIRE(capture->calls == 1);
            REQUIRE(capture->canceled);
            REQUIRE(outside);
            notified = true;
        }
    };
    auto context = std::make_shared<tib::editor_context>();
    context->initialize("original");
    auto request = std::make_shared<request_type>();
    const auto outside = context->add_mode(make_contextual_test_mode(), "outside");
    request->outside = outside;
    auto capture = make_contextual_test_mode<observed_mode_state>();
    request->capture = capture;
    request->initial_text = "parameter";
    REQUIRE(context->start_read_parameter(request));
    auto request_handle = context->get_bindings().back().handle;
    request->quote = context->start_quoted_insert();
    REQUIRE(request->quote);
    auto mode = capture;
    REQUIRE(context->add_mode(mode, "capture"));
    SECTION("Explicit cancellation")
    {
        context->cancel_read_parameter();
    }
    SECTION("Completion cancels unfinished inner captures")
    {
        request->expected_canceled = false;
        tib::cstring parameter;
        REQUIRE(context->accept_read_parameter(parameter));
        REQUIRE(parameter == "parameter");
    }
    SECTION("Raw request binding removal also cancels and restores")
    {
        request_handle.remove();
    }
    REQUIRE(request->notified);
    REQUIRE(outside);
    context->end_mode(outside, false);
}

TEST_CASE("Contextual command availability is independent of binding policy")
{
    auto context = std::make_shared<tib::editor_context>();
    context->initialize();
    auto table = std::make_shared<tib::key_table>();
    table->add("y", tib::binding_target_func("test-contextual-command"));
    const auto plain = context->add_bindings(table, tib::binding_policy::exclusive);
    static const tib::editor_command commands[] = {
        { "test-contextual-command", contextual_increment },
    };
    auto state = make_contextual_test_mode<contextual_test_state>();
    tib::rollback<contextual_test_state*> rb_increment(s_increment_state, state.get());
    auto outer = state;
    outer->policy = tib::binding_policy::overlay;
    outer->set_commands(commands);
    REQUIRE(context->add_mode(outer, "outer"));

    tib::binding_resolver resolver;
    resolver.add_target(context);
    auto resolved = resolver.step('y');
    REQUIRE(resolved.dispatch());
    REQUIRE(state->value == 'y');
    auto inner = context->add_mode(make_contextual_test_mode(), "exclusive");
    resolved = resolver.step('x');
    REQUIRE(resolved.dispatch());
    REQUIRE(state->value == 'y' + 'x');
    REQUIRE(state->get_handle());
    REQUIRE(inner);
    context->cancel_modes();
    REQUIRE(!inner);
    REQUIRE(!state->get_handle());
    REQUIRE(plain);
}

struct overlay_mode_state;
static overlay_mode_state* s_overlay_state = nullptr;

struct overlay_mode_state : contextual_test_state
{
    tib::binding_handle replacement;
    static int32_t replace_inner(tib::editor_context& ctx, int32_t, const char*, const tib::resolved_binding*)
    {
        auto* state = s_overlay_state;
        REQUIRE(state != nullptr);
        ctx.cancel_inner_modes(state->get_handle());
        state->replacement = ctx.add_mode(make_contextual_test_mode(), "replacement");
        REQUIRE(state->replacement);
        ++state->value;
        return 0;
    }
};

TEST_CASE("An outer command reached through an overlay can replace its inner scopes")
{
    auto context = std::make_shared<tib::editor_context>();
    context->initialize();
    auto state = make_contextual_test_mode<overlay_mode_state>();
    tib::rollback<overlay_mode_state*> rb_overlay(s_overlay_state, state.get());
    auto outer = state;
    static const tib::editor_command commands[] = {
        { "test-contextual-command", overlay_mode_state::replace_inner },
    };
    outer->set_commands(commands);
    REQUIRE(context->add_mode(outer, "outer"));
    auto table = std::make_shared<tib::key_table>();
    table->add("y", tib::binding_target_func("unused"));
    auto tables = std::make_shared<tib::key_table_list>();
    tables->push_back(table);
    auto old_state = make_contextual_test_mode<observed_mode_state>();
    auto inner = old_state;
    inner->bindings = tables;
    inner->policy = tib::binding_policy::overlay;
    REQUIRE(context->add_mode(inner, "old-inner"));

    tib::binding_resolver resolver;
    resolver.add_target(context);
    auto resolved = resolver.step('x');
    REQUIRE(resolved.dispatch());
    REQUIRE(old_state->calls == 1);
    REQUIRE(old_state->canceled);
    REQUIRE(!old_state->get_handle());
    REQUIRE(state->get_handle());
    REQUIRE(state->replacement);
    REQUIRE(state->value == 1);
    REQUIRE(context->get_bindings().size() == 2);
    context->end_mode(state->get_handle(), false);
    REQUIRE(!state->replacement);
}

TEST_CASE("Modes use their binding registration identity")
{
    auto context = std::make_shared<tib::editor_context>();
    auto other = std::make_shared<tib::editor_context>();
    context->initialize();
    other->initialize();
    const auto plain = context->add_bindings(tib::make_default_key_table());
    other->add_bindings(tib::make_default_key_table());
    auto local_state = make_contextual_test_mode<observed_mode_state>();
    auto local = local_state;
    REQUIRE(context->add_mode(local, "local"));
    auto foreign_state = make_contextual_test_mode<observed_mode_state>();
    auto foreign = foreign_state;
    REQUIRE(other->add_mode(foreign, "other"));
    REQUIRE(local_state->get_handle() == context->get_bindings().back().handle);
    REQUIRE(local_state->get_handle() != foreign_state->get_handle());
    context->end_mode(foreign_state->get_handle(), false);
    context->cancel_inner_modes(foreign_state->get_handle());
    context->end_mode(plain, false);
    context->end_mode({}, false);
    REQUIRE(local_state->get_handle());
    REQUIRE(foreign_state->get_handle());
    REQUIRE(local_state->calls == 0);
    auto foreign_handle = foreign_state->get_handle();
    foreign_handle.remove();
    REQUIRE(foreign_state->calls == 1);
    REQUIRE(local_state->calls == 0);
    context->end_mode(local_state->get_handle(), false);
    context->end_mode(local_state->get_handle(), true);
    REQUIRE(local_state->calls == 1);
    REQUIRE(plain);
}
