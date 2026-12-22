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

/* boot for the Switch 2 research emulator.                                                       */
/*                                                                                                */
/* Nintendo's boot KIP brings up the board (PMIC, clocks, pinmux, display, battery) before telling */
/* pm to start boot2. None of the T239 hardware it drives is emulated yet, so this performs only   */
/* the final software step. TODO(T239): add each hardware step as its device is modelled.         */

namespace ams {

    #if defined(AMS_OUNCE_BOOT_FATAL_LOG)
    namespace boot::fatal_log {
        Result Register();
        void Loop();
    }
    #endif

    #if defined(AMS_OUNCE_BOOT_VIRTUAL_INPUT)
    namespace boot::virtual_input {
        void Loop();
    }
    #endif

    #if defined(AMS_OUNCE_BOOT_KAIHEN)
    namespace boot::kaihen {
        void Initialize();
    }
    #endif

    #if defined(AMS_OUNCE_BOOT_INSTALL_TITLES)
    namespace boot::install_titles {
        void Start();
        void Wait();
    }
    #endif

    namespace boot {

        namespace {

            #if defined(AMS_OUNCE_BOOT_INSTALL_TITLES)
            constinit u8 g_heap_memory[96_KB];
            #else
            constinit u8 g_heap_memory[16_KB];
            #endif
            constinit lmem::HeapHandle g_heap_handle;

        }

        void *Allocate(size_t size) {
            return lmem::AllocateFromExpHeap(g_heap_handle, size);
        }

        void Deallocate(void *p, size_t size) {
            AMS_UNUSED(size);
            lmem::FreeToExpHeap(g_heap_handle, p);
        }

        void Log(const char *str) {
            static_cast<void>(svc::OutputDebugString(str, std::strlen(str)));
        }

    }

    namespace init {

        void InitializeSystemModule() {
            boot::g_heap_handle = lmem::CreateExpHeap(boot::g_heap_memory, sizeof(boot::g_heap_memory), lmem::CreateOption_ThreadSafe);
            R_ABORT_UNLESS(sm::Initialize());
        }

        void FinalizeSystemModule() { /* ... */ }

        void Startup() { /* ... */ }

    }

    void Main() {
        boot::Log("[boot] no T239 hardware init yet; notifying pm that boot finished\n");

        #if defined(AMS_OUNCE_BOOT_FATAL_LOG)
        R_ABORT_UNLESS(boot::fatal_log::Register());
        #endif

        /* Tell PM to start boot2. */
        R_ABORT_UNLESS(pmshellInitialize());
        R_ABORT_UNLESS(pmshellNotifyBootFinished());

        boot::Log("[boot] done\n");

        #if defined(AMS_OUNCE_BOOT_KAIHEN)
        boot::kaihen::Initialize();
        #endif

        #if defined(AMS_OUNCE_BOOT_INSTALL_TITLES)
        boot::install_titles::Start();
        #endif

        #if defined(AMS_OUNCE_BOOT_VIRTUAL_INPUT)
        boot::virtual_input::Loop();
        #endif

        #if defined(AMS_OUNCE_BOOT_INSTALL_TITLES)
        boot::install_titles::Wait();
        #endif

        #if defined(AMS_OUNCE_BOOT_FATAL_LOG)
        pmshellExit();
        boot::fatal_log::Loop();
        #endif
    }

}

void *operator new(size_t size) {
    return ams::boot::Allocate(size);
}

void *operator new(size_t size, const std::nothrow_t &) {
    return ams::boot::Allocate(size);
}

void operator delete(void *p) {
    return ams::boot::Deallocate(p, 0);
}

void operator delete(void *p, size_t size) {
    return ams::boot::Deallocate(p, size);
}

void *operator new[](size_t size) {
    return ams::boot::Allocate(size);
}

void *operator new[](size_t size, const std::nothrow_t &) {
    return ams::boot::Allocate(size);
}

void operator delete[](void *p) {
    return ams::boot::Deallocate(p, 0);
}

void operator delete[](void *p, size_t size) {
    return ams::boot::Deallocate(p, size);
}
