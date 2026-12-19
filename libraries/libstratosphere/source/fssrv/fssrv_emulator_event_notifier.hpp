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
#pragma once
#include <stratosphere.hpp>

namespace ams::fssrv::emu {

    /* fsp-srv's IEventNotifier objects: each client gets its own system event, and FS signals */
    /* every live notifier of a kind when that kind of event happens.                          */
    enum class EventNotifierKind {
        SdCardDetection,
        GameCardDetection,
        SystemDataUpdate,
        SdCardAwakenReady,
        GameCardAwakenReady,
    };

    class EventNotifier {
        NON_COPYABLE(EventNotifier);
        NON_MOVEABLE(EventNotifier);
        private:
            os::SystemEventType m_event;
            EventNotifierKind m_kind;
        public:
            explicit EventNotifier(EventNotifierKind kind);
            ~EventNotifier();

            Result GetEventHandle(ams::sf::OutCopyHandle out);

            EventNotifierKind GetKind() const { return m_kind; }
            void Signal() { os::SignalSystemEvent(std::addressof(m_event)); }
    };
    static_assert(fssrv::sf::IsIEventNotifier<EventNotifier>);

    /* Signals every live notifier of the kind. */
    void SignalEventNotifiers(EventNotifierKind kind);

}
