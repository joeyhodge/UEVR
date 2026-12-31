#include "QuadClient.hpp"
#include "QuadSession.hpp"
#include <quad_views_client.h>

namespace uevr::quadview {
LayerResult layer_settings(LayerPanel& panel, bool write, bool resize_enabled, const Journal& journal) {
    // mbucchia's client verifies the process and published defaults on connect.
    // Do not cache its mapping beyond this action or across XR sessions.
    namespace qv = quad_views_foveated;
    qv::Client client;
    return transact<qv::Settings, qv::Details>(client, panel, write, resize_enabled,
        [&](const qv::Details& info) {
            return journal.fits(info.peripheralWidth, info.peripheralHeight, info.focusWidth, info.focusHeight);
        });
}
} // namespace uevr::quadview
