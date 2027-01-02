// Mini Split Buddy - Copyright (c) 2026 the Mini Split Buddy authors. Licensed under the Mini Split Buddy Firmware License 1.0 (see LICENSE).
// apidoc.h - what of apiv1.cpp the cloud link uses: the documents and the command of the v1 API, without the web
// server's types, so that the host tests of cloud.cpp need none.
#pragma once
#include "api_core.h"
#include <Arduino.h>
#include <string>
#include <vector>

AcProtocol *apiProtocol();  // the running module; nullptr while there is none or a detection sweep runs
String climateJson();       // the neutral state document
std::string apiCapabilities();  // the document of GET /api/v1/capabilities
// A command as POST /api/v1/command applies it: the HTTP status, and in body the JSON the route answers with.
int apiRunCommand(const std::vector<JsonField> &fields, std::string &body);
