// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <vector>

#include "MockMagdaApi.hpp"
#include "RemoteTestScopes.hpp"
#include "magda/daw/api/remote_clients.hpp"
#include "magda/daw/api/remote_service.hpp"

using namespace magda;
using namespace magda::remote;
using magda::test::MockMagdaApi;

namespace {

/// The service asserts it runs on the JUCE message thread, and the test runner has
/// no MessageManager.
struct MessageThreadRelaxation {
    ScopedMessageThreadAssertionDisabler disabler;
};

juce::var emptyInput() {
    return juce::var(new juce::DynamicObject());
}

juce::var object(std::initializer_list<std::pair<const char*, juce::var>> fields) {
    auto* result = new juce::DynamicObject();
    for (const auto& [key, value] : fields)
        result->setProperty(key, value);
    return result;
}

juce::var names(std::initializer_list<const char*> scopes) {
    juce::Array<juce::var> array;
    for (const auto* scope : scopes)
        array.add(scope);
    return array;
}

/// A caller by the name it gave, with what it was granted.
RequestContext as(const char* name, ScopeSet scopes = allScopes()) {
    RequestContext context;
    context.clientName = name;
    context.scopes = scopes;
    return context;
}

Response run(RemoteApiService& service, const juce::String& name, const juce::var& input,
             RequestContext context = as("panel")) {
    Response captured;
    int completions = 0;
    service.dispatch(name, input, context, [&](Response response) {
        captured = std::move(response);
        ++completions;
    });
    REQUIRE(completions == 1);
    return captured;
}

bool matchesSchema(const Response& response, const char* operation) {
    return validateJson(response.result, OperationRegistry::instance().find(operation)->outputSchema)
        .empty();
}

/// The row of a client in an answer; void when it is not listed.
juce::var client(const Response& response, const char* name) {
    if (const auto* rows = response.result["clients"].getArray())
        for (const auto& row : *rows)
            if (row["name"].toString() == name)
                return row;
    return {};
}

bool has(const juce::var& list, const char* word) {
    const auto* array = list.getArray();
    return array != nullptr && array->contains(juce::var(word));
}

struct Clients {
    MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service{api};
    RemoteClientRegistry registry;
    std::vector<juce::String> closed;

    Clients() {
        service.setClientRegistry(&registry);
        registry.setDisconnectHandler("websocket", [this](const juce::String& connection) {
            closed.push_back(connection);
            registry.noteDisconnected(connection);
            return true;
        });
    }

    void connect(const char* id, const char* name) {
        ConnectedClient connection;
        connection.connectionId = id;
        connection.name = name;
        connection.transport = "websocket";
        connection.connectedAtMs = 1000;
        registry.noteConnected(connection);
    }
};

}  // namespace

TEST_CASE("clients.list shows who connects and what each may do", "[remote][permissions][clients]") {
    Clients fixture;
    auto& registry = fixture.registry;
    registry.setScopes("cursor", ScopeSet{Scope::Read, Scope::Edit});
    registry.scopesFor("reader");
    fixture.connect("ws:1:1", "cursor");
    fixture.connect("ws:1:2", "cursor");
    fixture.connect("ws:1:3", "newcomer");  // connected, and has asked for nothing yet

    const auto listed = run(fixture.service, "clients.list", emptyInput());
    REQUIRE(listed.ok);
    REQUIRE(matchesSchema(listed, "clients.list"));
    CHECK(listed.result["self"].toString() == "panel");
    CHECK(listed.result["scopes"].size() == static_cast<int>(SCOPE_COUNT));
    CHECK(has(listed.result["scopes"], "permissions"));
    REQUIRE(listed.result["clients"].size() == 3);
    REQUIRE(listed.result["requests"].size() == 0);

    const auto cursor = client(listed, "cursor");
    CHECK(has(cursor["scopes"], "read"));
    CHECK(has(cursor["scopes"], "edit"));
    CHECK_FALSE(has(cursor["scopes"], "transport"));
    REQUIRE(cursor["connections"].size() == 2);
    CHECK(cursor["connections"][0]["id"].toString() == "ws:1:1");
    CHECK(cursor["connections"][0]["transport"].toString() == "websocket");
    CHECK(static_cast<double>(cursor["firstSeenMs"]) > 0.0);

    CHECK(client(listed, "reader")["connections"].size() == 0);
    const auto newcomer = client(listed, "newcomer");
    CHECK(newcomer["scopes"].size() == 1);
    CHECK(has(newcomer["scopes"], "read"));
}

TEST_CASE("clients.setScopes grants and revokes from the next request on",
          "[remote][permissions][clients]") {
    Clients fixture;
    auto& registry = fixture.registry;
    registry.scopesFor("reader");

    const auto granted = run(fixture.service, "clients.setScopes",
                             object({{"client", "reader"}, {"scopes", names({"edit", "transport"})}}));
    REQUIRE(granted.ok);
    REQUIRE(matchesSchema(granted, "clients.setScopes"));
    // What the transports ask before every request.
    CHECK(registry.scopesFor("reader") == ScopeSet{Scope::Read, Scope::Edit, Scope::Transport});
    CHECK(has(client(granted, "reader")["scopes"], "read"));  // reading is never taken

    const auto revoked = run(fixture.service, "clients.setScopes",
                             object({{"client", "reader"}, {"scopes", names({"read", "transport"})}}));
    REQUIRE(revoked.ok);
    CHECK(registry.scopesFor("reader") == ScopeSet{Scope::Read, Scope::Transport});
    // What the user took away is not asked for again.
    CHECK(has(client(revoked, "reader")["declined"], "edit"));

    // A client that has not connected yet is remembered under the name it will give.
    const auto fresh = run(fixture.service, "clients.setScopes",
                           object({{"client", "Fresh Client"}, {"scopes", names({"session"})}}));
    REQUIRE(fresh.ok);
    CHECK(has(client(fresh, "fresh-client")["scopes"], "session"));
    CHECK(registry.peekScopes("fresh-client") == ScopeSet{Scope::Read, Scope::Session});

    CHECK(run(fixture.service, "clients.setScopes",
              object({{"client", "reader"}, {"scopes", names({"everything"})}}))
              .error.code == ErrorCode::ValidationFailed);
    CHECK(registry.scopesFor("reader") == ScopeSet{Scope::Read, Scope::Transport});
}

TEST_CASE("a client changes nothing about itself", "[remote][permissions][clients]") {
    Clients fixture;
    auto& registry = fixture.registry;
    registry.setScopes("cursor", ScopeSet{Scope::Read, Scope::Permissions});
    registry.notePermissionDenied("cursor", "websocket", Scope::Edit);
    fixture.connect("ws:1:1", "cursor");
    const auto cursor = as("cursor", ScopeSet{Scope::Read, Scope::Permissions});

    for (const auto& [operation, input] : std::initializer_list<std::pair<const char*, juce::var>>{
             {"clients.setScopes", object({{"client", "cursor"}, {"scopes", names({"edit"})}})},
             // The name is matched as it is stored, however it is written.
             {"clients.setScopes", object({{"client", " Cursor "}, {"scopes", names({"edit"})}})},
             {"clients.resolveRequest", object({{"client", "cursor"}, {"allow", true}})},
             {"clients.forget", object({{"client", "cursor"}})},
             {"clients.disconnect", object({{"client", "cursor"}})}}) {
        INFO(operation);
        const auto refused = run(fixture.service, operation, input, cursor);
        REQUIRE_FALSE(refused.ok);
        CHECK(refused.error.code == ErrorCode::PermissionDenied);
    }
    CHECK(registry.scopesFor("cursor") == ScopeSet{Scope::Read, Scope::Permissions});
    CHECK(fixture.closed.empty());
    // Another client with the scope may.
    REQUIRE(run(fixture.service, "clients.resolveRequest",
                object({{"client", "cursor"}, {"allow", true}}))
                .ok);
    CHECK(registry.scopesFor("cursor").has(Scope::Edit));
}

TEST_CASE("clients.forget and clients.disconnect", "[remote][permissions][clients]") {
    Clients fixture;
    auto& registry = fixture.registry;
    registry.setScopes("cursor", ScopeSet{Scope::Read, Scope::Edit});
    registry.scopesFor("reader");
    fixture.connect("ws:1:1", "cursor");
    fixture.connect("ws:1:2", "cursor");

    const auto disconnected =
        run(fixture.service, "clients.disconnect", object({{"client", "cursor"}}));
    REQUIRE(disconnected.ok);
    REQUIRE(matchesSchema(disconnected, "clients.disconnect"));
    CHECK(static_cast<int>(disconnected.result["disconnected"]) == 2);
    CHECK(fixture.closed.size() == 2);
    CHECK(client(disconnected, "cursor")["connections"].size() == 0);
    // It keeps what it was granted.
    CHECK(has(client(disconnected, "cursor")["scopes"], "edit"));
    // Nothing of a client that is remembered but not connected is closed.
    const auto idle = run(fixture.service, "clients.disconnect", object({{"client", "reader"}}));
    REQUIRE(idle.ok);
    CHECK(static_cast<int>(idle.result["disconnected"]) == 0);

    const auto forgotten = run(fixture.service, "clients.forget", object({{"client", "cursor"}}));
    REQUIRE(forgotten.ok);
    REQUIRE(matchesSchema(forgotten, "clients.forget"));
    CHECK(client(forgotten, "cursor").isVoid());
    CHECK_FALSE(registry.peekScopes("cursor").has_value());

    CHECK(run(fixture.service, "clients.forget", object({{"client", "cursor"}})).error.code ==
          ErrorCode::NotFound);
    CHECK(run(fixture.service, "clients.disconnect", object({{"client", "nobody"}})).error.code ==
          ErrorCode::NotFound);
}

TEST_CASE("a refused client waits in requests until it is answered",
          "[remote][permissions][clients]") {
    Clients fixture;
    auto& registry = fixture.registry;
    registry.scopesFor("reader");
    registry.notePermissionDenied("reader", "websocket", Scope::Edit);
    registry.notePermissionDenied("reader", "mcp", Scope::Transport);

    const auto listed = run(fixture.service, "clients.list", emptyInput());
    REQUIRE(listed.result["requests"].size() == 1);
    const auto& request = listed.result["requests"][0];
    CHECK(request["client"].toString() == "reader");
    CHECK(request["transports"].size() == 2);
    CHECK(has(request["scopes"], "edit"));
    CHECK(has(request["scopes"], "transport"));
    // Reading the list takes nothing from MAGDA's own window, which asks the same.
    CHECK(registry.nextPermissionRequest().has_value());

    const auto allowed = run(fixture.service, "clients.resolveRequest",
                             object({{"client", "reader"}, {"allow", true}}));
    REQUIRE(allowed.ok);
    REQUIRE(matchesSchema(allowed, "clients.resolveRequest"));
    CHECK(allowed.result["requests"].size() == 0);
    CHECK(registry.scopesFor("reader") == ScopeSet{Scope::Read, Scope::Edit, Scope::Transport});

    // Declined: it keeps what it has, and that scope does not ask again.
    registry.notePermissionDenied("reader", "websocket", Scope::Settings);
    const auto declined = run(fixture.service, "clients.resolveRequest",
                              object({{"client", "reader"}, {"allow", false}}));
    REQUIRE(declined.ok);
    CHECK_FALSE(registry.scopesFor("reader").has(Scope::Settings));
    CHECK(has(client(declined, "reader")["declined"], "settings"));
    registry.notePermissionDenied("reader", "websocket", Scope::Settings);
    CHECK(run(fixture.service, "clients.list", emptyInput()).result["requests"].size() == 0);

    CHECK(run(fixture.service, "clients.resolveRequest",
              object({{"client", "reader"}, {"allow", true}}))
              .error.code == ErrorCode::NotFound);
}

TEST_CASE("changing what clients may do has a scope of its own", "[remote][permissions][clients]") {
    Clients fixture;
    auto& registry = fixture.registry;
    registry.scopesFor("reader");
    const auto grant = object({{"client", "reader"}, {"scopes", names({"edit"})}});

    // Anyone admitted may see the list.
    REQUIRE(run(fixture.service, "clients.list", emptyInput(), as("guest", defaultClientScopes()))
                .ok);

    // Every scope but its own, together, is not enough: settings does not carry it.
    auto others = allScopes();
    others.remove(Scope::Permissions);
    for (const auto& [operation, input] : std::initializer_list<std::pair<const char*, juce::var>>{
             {"clients.setScopes", grant},
             {"clients.forget", object({{"client", "reader"}})},
             {"clients.disconnect", object({{"client", "reader"}})},
             {"clients.resolveRequest", object({{"client", "reader"}, {"allow", true}})}}) {
        INFO(operation);
        CHECK(run(fixture.service, operation, input, as("guest", others)).error.code ==
              ErrorCode::PermissionDenied);
    }
    CHECK(registry.scopesFor("reader") == defaultClientScopes());

    REQUIRE(run(fixture.service, "clients.setScopes", grant,
                as("guest", ScopeSet{Scope::Read, Scope::Permissions}))
                .ok);
    CHECK(registry.scopesFor("reader").has(Scope::Edit));
}

TEST_CASE("a service with no registry around it says so", "[remote][permissions][clients]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);
    CHECK(run(service, "clients.list", emptyInput()).error.code == ErrorCode::Conflict);
    CHECK(run(service, "clients.forget", object({{"client", "reader"}})).error.code ==
          ErrorCode::Conflict);
}
