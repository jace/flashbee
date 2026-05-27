#pragma once
#include <Arduino.h>
class PubSubClient;

namespace ha {

// Publishes all 5 sensor discovery payloads (retained). state_topic
// references mqtt_pfx + "/state"; availability_topic references
// mqtt_pfx + "/availability".
void publishAll(PubSubClient& mq, const String& mqtt_pfx);

}
