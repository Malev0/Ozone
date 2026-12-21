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
#include "fssrv_emulator_event_notifier.hpp"

namespace ams::fssrv::emu {

    namespace {

        constexpr size_t MaxNotifiers = 64;

        constinit os::SdkMutex g_notifier_lock;
        constinit EventNotifier *g_notifiers[MaxNotifiers] = {};

    }

    EventNotifier::EventNotifier(EventNotifierKind kind) : m_kind(kind) {
        R_ABORT_UNLESS(os::CreateSystemEvent(std::addressof(m_event), os::EventClearMode_AutoClear, true));

        /* The awaken-ready events say "the device is usable", not "it just woke": HOME waits on the SD   */
        /* card's, without a timeout, before every launch. Emulated devices never sleep, so they are set. */
        if (kind == EventNotifierKind::SdCardAwakenReady || kind == EventNotifierKind::GameCardAwakenReady) {
            this->Signal();
        }

        std::scoped_lock lk(g_notifier_lock);
        for (auto &slot : g_notifiers) {
            if (slot == nullptr) {
                slot = this;
                return;
            }
        }
        /* Past the table, the notifier still works but is never signalled. */
    }

    EventNotifier::~EventNotifier() {
        {
            std::scoped_lock lk(g_notifier_lock);
            for (auto &slot : g_notifiers) {
                if (slot == this) {
                    slot = nullptr;
                }
            }
        }
        os::DestroySystemEvent(std::addressof(m_event));
    }

    Result EventNotifier::GetEventHandle(ams::sf::OutCopyHandle out) {
        out.SetValue(os::GetReadableHandleOfSystemEvent(std::addressof(m_event)), false);
        R_SUCCEED();
    }

    void SignalEventNotifiers(EventNotifierKind kind) {
        std::scoped_lock lk(g_notifier_lock);
        for (auto *notifier : g_notifiers) {
            if (notifier != nullptr && notifier->GetKind() == kind) {
                notifier->Signal();
            }
        }
    }

}
