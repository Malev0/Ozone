/*
 * Copyright (c) Atmosphère-NX
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */
#include <stratosphere.hpp>
#include "bpmpmr_service.hpp"

/* bpmpmr for the Switch 2 research emulator: serves clkrst and the bpmpmr:* BPMP services.      */
/* The program id is provisional: the real host is in the boot package, which is not dumped.    */

namespace ams {

    namespace bpmpmr {

        namespace {

            enum PortIndex {
                PortIndex_Clkrst,
                PortIndex_I2c,
                PortIndex_Ptm,
                PortIndex_Usb,
                PortIndex_Count,
            };

            constexpr sm::ServiceName ClkrstServiceName = sm::ServiceName::Encode("clkrst");
            constexpr sm::ServiceName I2cServiceName    = sm::ServiceName::Encode("bpmpmr:i");
            constexpr sm::ServiceName PtmServiceName    = sm::ServiceName::Encode("bpmpmr:m");
            constexpr sm::ServiceName UsbServiceName    = sm::ServiceName::Encode("bpmpmr:u");

            /* 13 dumped modules use clkrst; each may hold a manager session. */
            constexpr size_t ClkrstMaxSessions = 32;
            constexpr size_t I2cMaxSessions    = 4;
            constexpr size_t PtmMaxSessions    = 4;
            constexpr size_t UsbMaxSessions    = 4;
            constexpr size_t MaxSessions       = ClkrstMaxSessions + I2cMaxSessions + PtmMaxSessions + UsbMaxSessions;

            struct ServerOptions {
                static constexpr size_t PointerBufferSize   = 0x400;
                static constexpr size_t MaxDomains          = 32;
                static constexpr size_t MaxDomainObjects    = 256;
                static constexpr bool CanDeferInvokeRequest = false;
                static constexpr bool CanManageMitmServers  = false;
            };

            class ServerManager final : public sf::hipc::ServerManager<PortIndex_Count, ServerOptions, MaxSessions> {
                private:
                    virtual ams::Result OnNeedsToAccept(int port_index, Server *server) override;
            };

            alignas(0x40) constinit u8 g_heap_memory[64_KB];
            constinit lmem::HeapHandle g_heap_handle = nullptr;
            constinit sf::ExpHeapAllocator g_object_allocator;

            constinit util::TypedStorage<ServerManager> g_server_manager = {};

            ams::Result ServerManager::OnNeedsToAccept(int port_index, Server *server) {
                switch (port_index) {
                    case PortIndex_Clkrst:
                        R_RETURN(this->AcceptImpl(server, ObjectFactory::CreateSharedEmplaced<impl::IClkrstManager, ClkrstManager>(std::addressof(g_object_allocator))));
                    case PortIndex_I2c:
                        R_RETURN(this->AcceptImpl(server, ObjectFactory::CreateSharedEmplaced<impl::II2cInterface, I2cService>(std::addressof(g_object_allocator))));
                    case PortIndex_Ptm:
                        R_RETURN(this->AcceptImpl(server, ObjectFactory::CreateSharedEmplaced<impl::IPtmInterface, PtmService>(std::addressof(g_object_allocator))));
                    case PortIndex_Usb:
                        R_RETURN(this->AcceptImpl(server, ObjectFactory::CreateSharedEmplaced<impl::IUnknownInterface, UnknownService>(std::addressof(g_object_allocator), "bpmpmr:u")));
                    AMS_UNREACHABLE_DEFAULT_CASE();
                }
            }

        }

        sf::ExpHeapAllocator *GetObjectAllocator() {
            return std::addressof(g_object_allocator);
        }

        void Log(const char *fmt, ...) {
            char buf[0x100];
            std::va_list vl;
            va_start(vl, fmt);
            const int len = util::TVSNPrintf(buf, sizeof(buf), fmt, vl);
            va_end(vl);
            static_cast<void>(svc::OutputDebugString(buf, std::min<size_t>(len, sizeof(buf) - 1)));
        }

        void *Allocate(size_t size) {
            return lmem::AllocateFromExpHeap(g_heap_handle, size);
        }

        void Deallocate(void *p, size_t size) {
            AMS_UNUSED(size);
            lmem::FreeToExpHeap(g_heap_handle, p);
        }

    }

    namespace init {

        void InitializeSystemModule() {
            bpmpmr::g_heap_handle = lmem::CreateExpHeap(bpmpmr::g_heap_memory, sizeof(bpmpmr::g_heap_memory), lmem::CreateOption_ThreadSafe);
            bpmpmr::g_object_allocator.Attach(bpmpmr::g_heap_handle);
            R_ABORT_UNLESS(sm::Initialize());
        }

        void FinalizeSystemModule() { /* ... */ }

        void Startup() { /* ... */ }

    }

    void NORETURN Exit(int rc) {
        AMS_UNUSED(rc);
        AMS_ABORT("Exit called by immortal process");
    }

    void Main() {
        bpmpmr::InitializeClkrst();

        util::ConstructAt(bpmpmr::g_server_manager);
        auto &server_manager = util::GetReference(bpmpmr::g_server_manager);
        R_ABORT_UNLESS(server_manager.RegisterServer(bpmpmr::PortIndex_Clkrst, bpmpmr::ClkrstServiceName, bpmpmr::ClkrstMaxSessions));
        R_ABORT_UNLESS(server_manager.RegisterServer(bpmpmr::PortIndex_I2c,    bpmpmr::I2cServiceName,    bpmpmr::I2cMaxSessions));
        R_ABORT_UNLESS(server_manager.RegisterServer(bpmpmr::PortIndex_Ptm,    bpmpmr::PtmServiceName,    bpmpmr::PtmMaxSessions));
        R_ABORT_UNLESS(server_manager.RegisterServer(bpmpmr::PortIndex_Usb,    bpmpmr::UsbServiceName,    bpmpmr::UsbMaxSessions));
        bpmpmr::Log("[bpmpmr] registered clkrst, bpmpmr:i, bpmpmr:m, bpmpmr:u\n");

        bpmpmr::StartPowerModules();

        server_manager.LoopProcess();
    }

}

void *operator new(size_t size) { return ams::bpmpmr::Allocate(size); }
void *operator new(size_t size, const std::nothrow_t &) { return ams::bpmpmr::Allocate(size); }
void operator delete(void *p) { return ams::bpmpmr::Deallocate(p, 0); }
void operator delete(void *p, size_t size) { return ams::bpmpmr::Deallocate(p, size); }
void *operator new[](size_t size) { return ams::bpmpmr::Allocate(size); }
void *operator new[](size_t size, const std::nothrow_t &) { return ams::bpmpmr::Allocate(size); }
void operator delete[](void *p) { return ams::bpmpmr::Deallocate(p, 0); }
void operator delete[](void *p, size_t size) { return ams::bpmpmr::Deallocate(p, size); }
