#include "ha_discovery.h"
#include "../settings.h"
#include <PubSubClient.h>

namespace ha {

static void one(PubSubClient& mq, const char* component, const char* obj_id,
                const char* name, const char* unit, const char* val_tpl,
                const char* device_class, const String& pfx) {
  char topic[160];
  snprintf(topic, sizeof(topic), "homeassistant/%s/%s/config", component, obj_id);
  char payload[640];
  snprintf(payload, sizeof(payload),
    "{\"name\":\"%s\","
    "\"uniq_id\":\"%s\","
    "\"stat_t\":\"%s/state\","
    "\"avty_t\":\"%s/availability\","
    "\"val_tpl\":\"%s\","
    "%s%s%s"
    "%s%s%s"
    "\"dev\":{\"ids\":[\"flashbee_%s\"],\"name\":\"Flashbee %s\","
    "\"mf\":\"hklein\",\"mdl\":\"AS3935\"}}",
    name, obj_id,
    pfx.c_str(), pfx.c_str(),
    val_tpl,
    unit ? "\"unit_of_meas\":\"" : "", unit ? unit : "", unit ? "\"," : "",
    device_class ? "\"dev_cla\":\"" : "", device_class ? device_class : "", device_class ? "\"," : "",
    settings::deviceId(), settings::deviceId());
  mq.publish(topic, payload, true);
}

void publishAll(PubSubClient& mq, const String& pfx) {
  const char* id = settings::deviceId();
  char obj[48];

  snprintf(obj, sizeof(obj), "flashbee_%s_strikes", id);
  one(mq, "sensor", obj, "Flashbee strikes", nullptr, "{{ value_json.strikes }}", nullptr, pfx);

  snprintf(obj, sizeof(obj), "flashbee_%s_distance", id);
  one(mq, "sensor", obj, "Flashbee last distance", "km", "{{ value_json.last_dist_km }}", "distance", pfx);

  snprintf(obj, sizeof(obj), "flashbee_%s_energy", id);
  one(mq, "sensor", obj, "Flashbee last energy", nullptr, "{{ value_json.last_e }}", nullptr, pfx);

  snprintf(obj, sizeof(obj), "flashbee_%s_rssi", id);
  one(mq, "sensor", obj, "Flashbee RSSI", "dBm", "{{ value_json.rssi }}", "signal_strength", pfx);

  snprintf(obj, sizeof(obj), "flashbee_%s_noise_fault", id);
  one(mq, "binary_sensor", obj, "Flashbee noise fault", nullptr,
      "{{ 'ON' if value_json.noise_fault else 'OFF' }}", "problem", pfx);

  {
    char topic[160];
    snprintf(topic, sizeof(topic),
             "homeassistant/select/flashbee_%s_profile/config", id);
    char payload[640];
    snprintf(payload, sizeof(payload),
      "{\"name\":\"Flashbee profile\","
      "\"uniq_id\":\"flashbee_%s_profile\","
      "\"stat_t\":\"%s/state\","
      "\"avty_t\":\"%s/availability\","
      "\"val_tpl\":\"{{ value_json.profile_mode }}\","
      "\"cmd_t\":\"%s/cmd\","
      "\"cmd_tpl\":\"profile {{ value }}\","
      "\"options\":[\"auto\",\"station\",\"portable\",\"stormchase\"],"
      "\"dev\":{\"ids\":[\"flashbee_%s\"],\"name\":\"Flashbee %s\","
      "\"mf\":\"hklein\",\"mdl\":\"AS3935\"}}",
      id, pfx.c_str(), pfx.c_str(), pfx.c_str(), id, id);
    mq.publish(topic, payload, true);
  }
}

}  // namespace ha
