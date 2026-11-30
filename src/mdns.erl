%
% This file is part of atomvm_mdns.
%
% Licensed under the Apache License, Version 2.0 (the "License");
% you may not use this file except in compliance with the License.
% You may obtain a copy of the License at
%
%    http://www.apache.org/licenses/LICENSE-2.0
%
% Unless required by applicable law or agreed to in writing, software
% distributed under the License is distributed on an "AS IS" BASIS,
% WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
% See the License for the specific language governing permissions and
% limitations under the License.
%
% SPDX-License-Identifier: Apache-2.0 OR LGPL-2.1-or-later
%

%%-----------------------------------------------------------------------------
%% @doc mDNS / DNS-SD (Zeroconf, Bonjour) for AtomVM on ESP32.
%%
%% Every function is a NIF implemented by the `atomvm_mdns' ESP-IDF component
%% (`nifs/atomvm_mdns.c', on top of espressif/mdns). AtomVM binds calls to
%% `mdns:F/A' to the NIF when it loads the calling module, so the bodies below
%% only run where the component is missing (an AtomVM image built without it,
%% or the BEAM): they raise `nif_error'.
%%
%% Call `start/1' once the Wi-Fi station has an IP address (or at least once
%% the network driver is started): the responder then follows the station on
%% its own, and announces the host and its services again after a reconnection.
%%
%% Strings are binaries or charlists. Errors are `{error, Reason}':
%% `not_started' (call `start/1' first), `einval', `enomem', `not_found'
%% (no answer before the timeout), `failed'.
%% @end
%%-----------------------------------------------------------------------------
-module(mdns).

-export([
    start/1,
    start/2,
    stop/0,
    add_service/5,
    remove_service/2,
    query_host/1,
    query_host/2,
    browse/3
]).

-type str() :: binary() | string().
-type ip_address() :: {byte(), byte(), byte(), byte()} | {char(), char(), char(), char(), char(), char(), char(), char()}.
-type service() :: #{
    addresses := [ip_address()],
    hostname := binary() | undefined,
    instance := binary() | undefined,
    port := 0..65535,
    txt := #{binary() => binary()}
}.

-export_type([str/0, ip_address/0, service/0]).

%% @equiv start(Hostname, Hostname)
-spec start(Hostname :: str()) -> ok | {error, atom()}.
start(_Hostname) ->
    erlang:nif_error(undefined).

%% @doc Starts the responder (if it is not running yet), answers for
%% `Hostname.local' and sets the default instance name of the services
%% (`InstanceName', a human readable name such as `"Living room fan"').
%% Calling it again changes the names.
-spec start(Hostname :: str(), InstanceName :: str()) -> ok | {error, atom()}.
start(_Hostname, _InstanceName) ->
    erlang:nif_error(undefined).

%% @doc Removes every service and stops the responder.
-spec stop() -> ok.
stop() ->
    erlang:nif_error(undefined).

%% @doc Announces a service, for instance
%% `add_service(<<"Fan">>, <<"_http">>, <<"_tcp">>, 80, #{<<"path">> => <<"/">>})'.
%% `Instance' may be `undefined' (instance name of `start/2'). TXT keys and
%% values are binaries or strings. `{error, einval}' if this instance of the service
%% (`Type'.`Proto') is already announced.
-spec add_service(
    Instance :: str() | undefined,
    Type :: str(),
    Proto :: str(),
    Port :: 0..65535,
    Txt :: #{str() => str()}
) -> ok | {error, atom()}.
add_service(_Instance, _Type, _Proto, _Port, _Txt) ->
    erlang:nif_error(undefined).

%% @doc Withdraws a service announced by `add_service/5'.
-spec remove_service(Type :: str(), Proto :: str()) -> ok | {error, atom()}.
remove_service(_Type, _Proto) ->
    erlang:nif_error(undefined).

%% @equiv query_host(Name, 2000)
-spec query_host(Name :: str()) -> {ok, {byte(), byte(), byte(), byte()}} | {error, atom()}.
query_host(_Name) ->
    erlang:nif_error(undefined).

%% @doc IPv4 address of `Name' (`"printer"' or `"printer.local"'). Blocks the
%% calling scheduler until the first answer, or `TimeoutMs' (at most 30000):
%% `{error, not_found}'.
-spec query_host(Name :: str(), TimeoutMs :: non_neg_integer()) ->
    {ok, {byte(), byte(), byte(), byte()}} | {error, atom()}.
query_host(_Name, _TimeoutMs) ->
    erlang:nif_error(undefined).

%% @doc Services of a type on the local network, for instance
%% `browse(<<"_http">>, <<"_tcp">>, 3000)'. Blocks the calling scheduler for
%% `TimeoutMs' (at most 30000) and returns every answer received meanwhile (at
%% most 32; a device may appear once per IP version).
-spec browse(Type :: str(), Proto :: str(), TimeoutMs :: non_neg_integer()) ->
    {ok, [service()]} | {error, atom()}.
browse(_Type, _Proto, _TimeoutMs) ->
    erlang:nif_error(undefined).
