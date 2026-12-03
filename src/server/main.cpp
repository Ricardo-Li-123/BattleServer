#include "common/Constants.h"
#include "common/Log.h"

#include "battle.pb.h"

int main() {
    GOOGLE_PROTOBUF_VERIFY_VERSION;

    LOG_INFO("BattleServer v" << bs::kServerVersion
             << " | tick_rate=" << bs::kTickRate
             << "Hz | default_port=" << bs::kDefaultPort);

    google::protobuf::ShutdownProtobufLibrary();
    return 0;
}
