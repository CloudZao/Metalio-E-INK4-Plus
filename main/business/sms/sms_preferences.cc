#include "business/sms/sms_preferences.h"
#include "infra/storage/settings.h"

static constexpr const char* kNs = "sms";
static constexpr const char* kVibeKey = "vib";

bool SmsVibrationIsEnabled() {
    Settings settings(kNs, false);
    return settings.GetBool(kVibeKey, true);
}

bool SmsVibrationSetEnabled(bool enabled) {
    Settings settings(kNs, true);
    return settings.SetBool(kVibeKey, enabled) && settings.Commit();
}
