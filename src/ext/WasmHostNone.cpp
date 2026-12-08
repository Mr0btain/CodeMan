// The extension host in a build without wasmtime (CODEMAN_WASM=OFF): code extensions don't run, and say so

#include "ext/WasmHost.hpp"

namespace cm {

struct ExtensionHost::Impl {
    ExtensionServices services;
    std::vector<std::string> ids;
};

bool ExtensionHost::available()
{
    return false;
}

std::string ExtensionHost::runtimeVersion()
{
    return {};
}

ExtensionHost::ExtensionHost(ExtensionServices services, ExtensionLimits) : impl_(std::make_shared<Impl>())
{
    impl_->services = std::move(services);
}

ExtensionHost::~ExtensionHost() = default;

void ExtensionHost::start(const std::string& id, std::string)
{
    impl_->ids.push_back(id);
    if (impl_->services.post && impl_->services.stopped)
        impl_->services.post([stopped = impl_->services.stopped, id] {
            stopped(id, "this build of CodeMan can't run code extensions (it was built without WebAssembly support)");
        });
}

void ExtensionHost::start(const std::string& id, std::string component, std::uint32_t, std::string)
{
    start(id, std::move(component));
}

void ExtensionHost::setPermissions(const std::string&, std::uint32_t) {}

std::uint32_t ExtensionHost::permissions(const std::string&) const
{
    return 0;
}

void ExtensionHost::runCommand(const std::string&, const std::string&) {}
void ExtensionHost::panelEvent(const std::string&, const std::string&, const std::string&, const std::string&, bool) {}
void ExtensionHost::event(const ExtensionEvent&) {}
void ExtensionHost::stop(const std::string&) {}

ExtensionHost::State ExtensionHost::state(const std::string&) const
{
    return State::Stopped;
}

std::vector<std::string> ExtensionHost::extensions() const
{
    return impl_->ids;
}

} // namespace cm
