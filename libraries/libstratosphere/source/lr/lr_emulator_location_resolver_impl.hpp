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
#include "lr_redirect_only_location_resolver_impl.hpp"

namespace ams::lr {

    /* Research-emulator stand-in for ContentLocationResolverImpl while there is no content meta */
    /* database: redirections behave as usual, and an unredirected program resolves to a path     */
    /* naming its program id. On firmware 20.0.0+ FS opens code by program id and ignores the path. */
    class EmulatorLocationResolverImpl : public RedirectOnlyLocationResolverImpl {
        public:
            Result ResolveProgramPath(sf::Out<Path> out, ncm::ProgramId id) {
                if (R_SUCCEEDED(RedirectOnlyLocationResolverImpl::ResolveProgramPath(out, id))) {
                    R_SUCCEED();
                }

                Path path = {};
                util::TSNPrintf(path.str, sizeof(path.str), "@Emu:/%016lx/", id.value);
                *out = path;
                R_SUCCEED();
            }
    };
    static_assert(IsILocationResolver<EmulatorLocationResolverImpl>);

}
