// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// Temperatures as the web app shows them. The API carries degrees Celsius; "u" is the account's unit, "F" or "C", and
// "s" the set point's step in °C (capabilities "target"."step": 0.5 or 1).
"use strict";
var TEMP = (function () {
  // Anything but "C" is Fahrenheit, a reply without a unit too.
  function unit(u) { return u === "C" ? "C" : "F"; }
  // °C as the number shown: a whole degree Fahrenheit, or Celsius with at most one decimal.
  function number(c, u) { return unit(u) === "F" ? Math.round(c * 9 / 5 + 32) : Math.round(c * 10) / 10; }
  // A room or outdoor reading with its unit.
  function reading(c, u) {
    if (typeof c !== "number") return "\u2013";
    return unit(u) === "F" ? number(c, u) + " \u00B0F" : c.toFixed(1) + " \u00B0C";
  }
  // The number shown as the °C to send: a Fahrenheit value goes to the nearest step.
  function toC(v, u, s) { return unit(u) === "C" ? v : Math.round((v - 32) * 5 / 9 / s) * s; }
  // The dongle's texts that hold °C ("target outside 16..32", "bad target (17.0..30.0)", "setpoint outside 16..32",
  // "set point 31.0 not sent (16.0..30.0)"), with the numbers and the unit as the account shows them.
  function reword(text, u) {
    var s = String(text);
    if (unit(u) === "C") return s;
    var f = function (c) { return number(Number(c), "F"); };
    return s.replace(/set point (-?\d+(?:\.\d+)?) not sent \((-?\d+(?:\.\d+)?)\.\.(-?\d+(?:\.\d+)?)\)/g,
      function (m, v, a, b) { return "set point " + f(v) + " \u00B0F not sent (" + f(a) + ".." + f(b) + " \u00B0F)"; })
      .replace(/bad target \((-?\d+(?:\.\d+)?)\.\.(-?\d+(?:\.\d+)?)(?:, whole degrees)?\)/g,
        function (m, a, b) { return "bad target (" + f(a) + ".." + f(b) + " \u00B0F)"; })
      .replace(/(target|setpoint) outside (-?\d+(?:\.\d+)?)\.\.(-?\d+(?:\.\d+)?)/g,
        function (m, what, a, b) { return what + " outside " + f(a) + ".." + f(b) + " \u00B0F"; });
  }
  return { unit: unit, number: number, reading: reading, toC: toC, reword: reword };
})();
