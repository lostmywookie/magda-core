// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <map>
#include <optional>

#include "remote_clients.hpp"
#include "remote_handler_fields.hpp"
#include "remote_handlers.hpp"
#include "remote_scopes.hpp"

/**
 * @file
 * @brief The Clients page of the Connections settings, and the question a refused client raises.
 *
 * Who has connected, what each may do, and what was refused and waits for an answer. In
 * the window the user ticks a scope per client and answers "Remote client permissions";
 * a MAGDA with no window has neither, so a client the user trusts with the `permissions`
 * scope does it for them. No client may change what it may do itself: that would make the
 * scope a way to take every other one.
 */

namespace magda::remote::handlers {

namespace {

juce::var requestJson(const PermissionRequest& request) {
    auto* item = new juce::DynamicObject();
    item->setProperty("client", request.client);
    item->setProperty("transports", juce::var(request.transports));
    item->setProperty("scopes", scopesToJson(request.scopes));
    return item;
}

juce::var clientsJson(RemoteClientRegistry& registry, const RequestContext& context) {
    const auto connections = registry.connections();

    // A client that connected and has asked for nothing yet has no grant of its own:
    // it is listed with what it would be given.
    std::map<juce::String, ClientGrant> rows;
    for (const auto& grant : registry.grants())
        rows[grant.name] = grant;
    for (const auto& connection : connections) {
        auto& row = rows[connection.name];
        if (row.name.isEmpty())
            row.name = connection.name;
    }

    juce::Array<juce::var> clients;
    for (const auto& [name, grant] : rows) {
        juce::Array<juce::var> open;
        for (const auto& connection : connections) {
            if (connection.name != name)
                continue;
            auto* item = new juce::DynamicObject();
            item->setProperty("id", connection.connectionId);
            item->setProperty("transport", connection.transport);
            item->setProperty("connectedAtMs", static_cast<double>(connection.connectedAtMs));
            open.add(item);
        }
        auto* item = new juce::DynamicObject();
        item->setProperty("name", name);
        item->setProperty("scopes", scopesToJson(grant.scopes));
        item->setProperty("declined", scopesToJson(grant.dismissedPrompts));
        item->setProperty("connections", open);
        item->setProperty("firstSeenMs", static_cast<double>(grant.firstSeenMs));
        item->setProperty("lastSeenMs", static_cast<double>(grant.lastSeenMs));
        clients.add(item);
    }

    juce::Array<juce::var> requests;
    for (const auto& request : registry.pendingPermissionRequests())
        requests.add(requestJson(request));

    auto* result = new juce::DynamicObject();
    result->setProperty("self", normaliseClientName(context.clientName));
    result->setProperty("scopes", scopesToJson(allScopes()));
    result->setProperty("clients", clients);
    result->setProperty("requests", requests);
    return result;
}

HandlerResult noRegistry() {
    return HandlerResult::fail(ErrorCode::Conflict, "this MAGDA keeps no list of clients");
}

/// The client a request names, or why the caller may not touch it.
std::optional<HandlerResult> readClient(const juce::var& input, const RequestContext& context,
                                        juce::String& client) {
    if (context.clients == nullptr)
        return noRegistry();
    client = normaliseClientName(input["client"].toString());
    if (client == normaliseClientName(context.clientName))
        return HandlerResult::fail(ErrorCode::PermissionDenied,
                                   "a client cannot change what it may do itself");
    return std::nullopt;
}

bool isConnected(const RemoteClientRegistry& registry, const juce::String& client) {
    for (const auto& connection : registry.connections())
        if (connection.name == client)
            return true;
    return false;
}

}  // namespace

HandlerResult clientsList(MagdaApi&, const juce::var&, const RequestContext& context) {
    if (context.clients == nullptr)
        return noRegistry();
    return HandlerResult::ok(clientsJson(*context.clients, context));
}

HandlerResult clientsSetScopes(MagdaApi&, const juce::var& input, const RequestContext& context) {
    juce::String client;
    if (auto refusal = readClient(input, context, client))
        return *refusal;
    auto& registry = *context.clients;
    // Reading comes with being admitted at all.
    const auto scopes = scopesFromJson(input["scopes"]).add(Scope::Read);
    const auto before = registry.peekScopes(client);
    registry.setScopes(client, scopes);
    const auto result = clientsJson(registry, context);
    return before && *before == scopes ? HandlerResult::unchanged(result)
                                       : HandlerResult::ok(result);
}

HandlerResult clientsForget(MagdaApi&, const juce::var& input, const RequestContext& context) {
    juce::String client;
    if (auto refusal = readClient(input, context, client))
        return *refusal;
    auto& registry = *context.clients;
    if (!registry.peekScopes(client))
        return HandlerResult::fail(ErrorCode::NotFound,
                                   "nothing is remembered about a client " + client);
    registry.forget(client);
    return HandlerResult::ok(clientsJson(registry, context));
}

HandlerResult clientsDisconnect(MagdaApi&, const juce::var& input, const RequestContext& context) {
    juce::String client;
    if (auto refusal = readClient(input, context, client))
        return *refusal;
    auto& registry = *context.clients;
    if (!registry.peekScopes(client) && !isConnected(registry, client))
        return HandlerResult::fail(ErrorCode::NotFound, "there is no client " + client);
    const int closed = registry.disconnectClient(client);
    auto result = clientsJson(registry, context);
    result.getDynamicObject()->setProperty("disconnected", closed);
    return closed > 0 ? HandlerResult::ok(result) : HandlerResult::unchanged(result);
}

HandlerResult clientsResolveRequest(MagdaApi&, const juce::var& input,
                                    const RequestContext& context) {
    juce::String client;
    if (auto refusal = readClient(input, context, client))
        return *refusal;
    auto& registry = *context.clients;
    for (const auto& request : registry.pendingPermissionRequests()) {
        if (request.client != client)
            continue;
        // What is answered is what the list showed: a scope refused since then asks again.
        registry.resolvePermissionRequest(client, request.scopes, readBool(input, "allow"));
        return HandlerResult::ok(clientsJson(registry, context));
    }
    return HandlerResult::fail(ErrorCode::NotFound,
                               "the client " + client + " waits for no answer");
}

}  // namespace magda::remote::handlers
