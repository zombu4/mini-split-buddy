# openHAB

Two ways to connect a Mini Split Buddy dongle to openHAB: over its HTTP API, or over MQTT. The files below are
written from the openHAB documentation and the dongle's API ([api.md](api.md)); they have not been run against an
openHAB installation.

openHAB's MQTT binding page lists Home Assistant climate components as not yet supported, so the MQTT example uses
generic MQTT channels instead of discovery.

Documentation used:

- HTTP binding: <https://www.openhab.org/addons/bindings/http/>
- MQTT binding: <https://www.openhab.org/addons/bindings/mqtt/>
- JSONPath transformation: <https://www.openhab.org/addons/transformations/jsonpath/>
- Items: <https://www.openhab.org/docs/configuration/items.html>

In the examples `minisplit-1` is the dongle's host name (and MQTT base topic). Temperatures are degrees Celsius; the
items are plain `Number` items, so that the dongle receives a bare number.

## HTTP

Add-ons: the HTTP binding, the JSONPath transformation, and JavaScript scripting for the inline `JS(...)` command
transformations.

`things/minisplit.things`:

```dsl
Thing http:url:minisplit "Mini Split" [
    baseURL="http://minisplit-1.local/api/v1",
    refresh=10,
    commandMethod="POST",
    contentType="application/x-www-form-urlencoded"
] {
    Channels:
        Type string : mode   "Mode"   [ stateExtension="state", commandExtension="command",
                                        stateTransformation="JSONPATH($.mode)", commandTransformation="JS(| 'mode=' + input)" ]
        Type number : target "Target" [ stateExtension="state", commandExtension="command",
                                        stateTransformation="JSONPATH($.target)", commandTransformation="JS(| 'target=' + input)" ]
        Type string : fan    "Fan"    [ stateExtension="state", commandExtension="command",
                                        stateTransformation="JSONPATH($.fan)", commandTransformation="JS(| 'fan=' + input)" ]
        Type string : swing  "Swing"  [ stateExtension="state", commandExtension="command",
                                        stateTransformation="JSONPATH($.swing)", commandTransformation="JS(| 'swing=' + input)" ]
        Type number : room   "Room"   [ stateExtension="state", mode="READONLY", stateTransformation="JSONPATH($.room)" ]
        Type switch : sleep  "Sleep"  [ stateExtension="state", commandExtension="command",
                                        stateTransformation="JSONPATH($.extras.sleep)",
                                        commandTransformation="JS(| 'sleep=' + input)", onValue="true", offValue="false" ]
}
```

With a web user set on the dongle, add `username="..."` and `password="..."` to the Thing.

`items/minisplit.items`:

```dsl
String MiniSplit_Mode   "Mode [%s]"        { channel="http:url:minisplit:mode" }
Number MiniSplit_Target "Target [%.1f °C]" { channel="http:url:minisplit:target" }
String MiniSplit_Fan    "Fan [%s]"         { channel="http:url:minisplit:fan" }
String MiniSplit_Swing  "Swing [%s]"       { channel="http:url:minisplit:swing" }
Number MiniSplit_Room   "Room [%.1f °C]"   { channel="http:url:minisplit:room" }
Switch MiniSplit_Sleep  "Sleep"            { channel="http:url:minisplit:sleep" }
```

Send the mode names of the API (`off`, `auto`, `cool`, `dry`, `heat`, `fan_only`). Switch off with `off` as the mode.
Which fan speeds, swing values and switches the unit has is in `GET /api/v1/capabilities`; leave out what it lacks.

## MQTT

Set the broker on the dongle under Settings > Home Assistant and MQTT. Add-ons: the MQTT binding and the JSONPath transformation.

`things/minisplit.things`:

```dsl
Bridge mqtt:broker:home [ host="broker.local" ]

Thing mqtt:topic:minisplit "Mini Split" (mqtt:broker:home) [
    availabilityTopic="minisplit-1/availability", payloadAvailable="online", payloadNotAvailable="offline"
] {
    Channels:
        Type string : mode   "Mode"   [ stateTopic="minisplit-1/state", transformationPattern="JSONPATH($.climate.mode)",
                                        commandTopic="minisplit-1/set/mode" ]
        Type number : target "Target" [ stateTopic="minisplit-1/state", transformationPattern="JSONPATH($.climate.target)",
                                        commandTopic="minisplit-1/set/temperature" ]
        Type string : fan    "Fan"    [ stateTopic="minisplit-1/state", transformationPattern="JSONPATH($.climate.fan)",
                                        commandTopic="minisplit-1/set/fan" ]
        Type string : swing  "Swing"  [ stateTopic="minisplit-1/state", transformationPattern="JSONPATH($.climate.swing)",
                                        commandTopic="minisplit-1/set/swing" ]
        Type number : room   "Room"   [ stateTopic="minisplit-1/state", transformationPattern="JSONPATH($.climate.room)" ]
        Type switch : sleep  "Sleep"  [ stateTopic="minisplit-1/state",
                                        transformationPattern="JSONPATH($.climate.extras.sleep)",
                                        commandTopic="minisplit-1/set/sleep", on="true", off="false" ]
        Type switch : clean  "Weekly self clean" [ stateTopic="minisplit-1/state",
                                        transformationPattern="JSONPATH($.self_clean_schedule.enabled)",
                                        commandTopic="minisplit-1/set/clean_schedule", on="true", off="false" ]
        Type string : error  "Refused command" [ stateTopic="minisplit-1/error" ]
}
```

`items/minisplit.items`:

```dsl
String MiniSplit_Mode   "Mode [%s]"            { channel="mqtt:topic:minisplit:mode" }
Number MiniSplit_Target "Target [%.1f °C]"     { channel="mqtt:topic:minisplit:target" }
String MiniSplit_Fan    "Fan [%s]"             { channel="mqtt:topic:minisplit:fan" }
String MiniSplit_Swing  "Swing [%s]"           { channel="mqtt:topic:minisplit:swing" }
Number MiniSplit_Room   "Room [%.1f °C]"       { channel="mqtt:topic:minisplit:room" }
Switch MiniSplit_Sleep  "Sleep"                { channel="mqtt:topic:minisplit:sleep" }
Switch MiniSplit_Clean  "Weekly self clean"    { channel="mqtt:topic:minisplit:clean" }
String MiniSplit_Error  "Refused command [%s]" { channel="mqtt:topic:minisplit:error" }
```

The `clean` channel is only useful with a unit that can run a self clean (AUX, Haier hOn).
