// Package entry point for deki-http.
#include "DekiHttpPackage.h"
#include <deki/interop/Plugin.h>
#include <deki/LogSystem.h>
#include "DekiHttp.h"

extern void DekiHttpRegisterComponents();
extern int DekiHttpGetAutoComponentCount();
extern const Deki::ComponentMeta* DekiHttpGetAutoComponentMeta(int index);

namespace DekiHttp
{

#ifdef DEKI_EDITOR

static bool s_HttpRegistered = false;

// The exports below are C symbols at global scope; the package's own
// registration helpers and statics live in its namespace.
using namespace DekiHttp;

extern "C"
{
    DEKI_HTTP_API int DekiHttpEnsureRegistered()
    {
        if (s_HttpRegistered)
        {
            return ::DekiHttpGetAutoComponentCount();
        }
        s_HttpRegistered = true;
        ::DekiHttpRegisterComponents();
        return ::DekiHttpGetAutoComponentCount();
    }

    DEKI_PLUGIN_API const char* DekiPluginGetName()
    {
        return "Deki HTTP Package";
    }
    DEKI_PLUGIN_API const char* DekiPluginGetVersion()
    {
#ifdef DEKI_PACKAGE_VERSION
        return DEKI_PACKAGE_VERSION;
#else
        return "0.0.0-dev";
#endif
    }
    DEKI_PLUGIN_API int DekiPluginInit()
    {
        return 0;
    }
    DEKI_PLUGIN_API void DekiPluginShutdown()
    {
        s_HttpRegistered = false;
        DekiHttp::SetCurrent(nullptr);
    }
    DEKI_PLUGIN_API int DekiPluginGetComponentCount()
    {
        return ::DekiHttpGetAutoComponentCount();
    }
    DEKI_PLUGIN_API const Deki::ComponentMeta* DekiPluginGetComponentMeta(int index)
    {
        return ::DekiHttpGetAutoComponentMeta(index);
    }
    DEKI_PLUGIN_API void DekiPluginRegisterComponents()
    {
        DekiHttpEnsureRegistered();
    }

}  // extern "C"

#endif  // DEKI_EDITOR
}  // namespace DekiHttp
