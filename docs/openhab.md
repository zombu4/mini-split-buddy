# openHAB

Three ways to connect a Mini Split Buddy dongle to openHAB: by discovery over MQTT (openHAB finds it), with your own
MQTT files, or over its HTTP API. What follows is written from the openHAB documentation and source and from the
dongle's API ([api.md](api.md)); it has not been run against an openHAB installation.

## Discovery

openHAB's Home Assistant binding reads the discovery messages the dongle publishes for Home Assistant.

**Add-on by openHAB version** (from the binding's source, not run):

| openHAB | Add-on | What appears |
|---|---|---|
| 5.1 and later | Home Assistant binding ([docs](https://www.openhab.org/addons/bindings/homeassistant/)) | all entities below |
| 4.0 to 5.0 | the MQTT binding's Home Assistant part, `mqtt.homeassistant` ([4.3.0 README](https://raw.githubusercontent.com/openhab/openhab-addons/4.3.0/bundles/org.openhab.binding.mqtt.homeassistant/README.md)) | all entities below |
| 3.2 to 3.4 | the same, `mqtt.homeassistant` | climate, switches, sensors and binary sensors; no number or select entities ([ComponentFactory 3.4.0](https://raw.githubusercontent.com/openhab/openhab-addons/3.4.0/bundles/org.openhab.binding.mqtt.homeassistant/src/main/java/org/openhab/binding/mqtt/homeassistant/internal/component/ComponentFactory.java)) |

The dongle publishes climate, sensor, binary sensor, switch, number and select entities.

**Steps:**

1. Install the MQTT binding and, from 5.1 on, the Home Assistant binding.
2. Add an MQTT broker Thing for your broker.
3. On the dongle, under **Settings > Home Assistant and MQTT**: enable MQTT, enter the broker, leave **Announce to Home
   Assistant / openHAB** on and keep the discovery prefix `homeassistant`. openHAB's inbox only looks
   under that prefix ([binding docs](https://www.openhab.org/addons/bindings/homeassistant/)).
4. Once the unit has reported its status, a Thing named after the dongle appears in the Inbox. Add it.

**Channels.** The climate entity gives mode, target temperature, current temperature, fan mode and swing
([Climate, 3.4.0](https://raw.githubusercontent.com/openhab/openhab-addons/3.4.0/bundles/org.openhab.binding.mqtt.homeassistant/src/main/java/org/openhab/binding/mqtt/homeassistant/internal/component/Climate.java)).
Further channels depend on the unit: see the entity table in [api.md](api.md#home-assistant-discovery).
With an AUX unit (4 MB and RTL8720CF builds), while the setting "Unit holds its own temperature in AUTO" is on
(default), the dongle sends no target temperature in `auto`: a command is refused (`<prefix>/error`) and the sitemap or
widget control has no effect there.
A Midea unit that announces fresh air, jet cool, quiet outdoor unit, iECO or gear (4 MB and RTL8720CF builds) gets
channels for them. They are untested: not tried on any unit, nor with openHAB.
With a TCL or a Haier smartAir2 unit (4 MB and RTL8720CF builds) there is also a **Unit code** channel: the code
numbers the unit sends (`42, 49`, or `none`), whose meaning is not known or not confirmed. It is no alarm. Not tried
with openHAB or with such a unit.

**Items.** openHAB does not create Items or place the unit in its model by itself. In MainUI, open the Thing's
**Channels** tab and use **Add Equipment to Model** ([tutorial](https://www.openhab.org/docs/tutorial/model.html)).
Tags that fit, from openHAB's
[tag list](https://raw.githubusercontent.com/openhab/openhab-core/main/bundles/org.openhab.core.semantics/model/SemanticTags.csv):

| Item | Semantic class | Property |
|---|---|---|
| the group for the unit | Equipment `HVAC` | |
| target temperature | Point `Setpoint` | `Temperature` |
| current, room and outdoor temperatures | Point `Measurement` | `Temperature` |
| mode, fan mode, swing | Point `Control` | |
| on / off settings | Point `Switch` | |
| link, self clean result | Point `Status` | |

**Temperatures** are declared as Celsius; an openHAB system set to Fahrenheit converts them.

openHAB can announce itself on `homeassistant/status`, when that option of the binding is on
([source](https://raw.githubusercontent.com/openhab/openhab-addons/main/bundles/org.openhab.binding.homeassistant/src/main/java/org/openhab/binding/homeassistant/internal/discovery/HomeAssistantDiscovery.java)).
The dongle then publishes its discovery messages again.

## Own MQTT files

Use these instead of discovery if you want to choose the channels yourself. Set the broker on the dongle under
Settings > Home Assistant and MQTT. Add-ons: the [MQTT binding](https://www.openhab.org/addons/bindings/mqtt/) and the
[JSONPath transformation](https://www.openhab.org/addons/transformations/jsonpath/).

In the examples `minisplit-1` is the dongle's MQTT base topic and host name; use yours. Temperatures are degrees
Celsius; the items are plain `Number` items, so that the dongle receives a bare number
([Items](https://www.openhab.org/docs/configuration/items.html)).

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

The `clean` channel is only useful with a unit that can run a self clean (AUX, Haier hOn, Midea units that report the
function).

With an AUX unit (4 MB and RTL8720CF builds), while the setting "Unit holds its own temperature in AUTO" is on
(default), the dongle sends no target in `auto`: a command to the `target` channel is refused (the reason arrives on
`<prefix>/error`), and the sitemap or widget control has no effect there.

## HTTP

Add-ons: the [HTTP binding](https://www.openhab.org/addons/bindings/http/), the JSONPath transformation, and
JavaScript scripting for the inline `JS(...)` command transformations.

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

With a web user set on the dongle, add `username="..."` and `password="..."` to the Thing. The host name of a dongle
with an automatic name changes once its protocol is known (see the README), so use the current one.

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

With an AUX unit (4 MB and RTL8720CF builds), while the setting "Unit holds its own temperature in AUTO" is on
(default), the dongle sends no target in `auto`: a command to the `target` channel is answered with HTTP 409, and the
sitemap or widget control has no effect there.
