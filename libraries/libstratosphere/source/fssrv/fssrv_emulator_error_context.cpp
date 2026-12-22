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
#include "fssrv_emulator_error_context.hpp"

#if defined(ATMOSPHERE_BOARD_NINTENDO_OUNCE)

/* [STOCK] The 23.0.1 FS of Switch 2 registers the errors it raises with glue's error context service     */
/* (ectx:w), and returns them with the number it gets in the top bits: bit 31 is set and bits 22 to 30 are */
/* the context descriptor. ectx:r gives the context back for a descriptor. FS results with a description   */
/* below 1000 (a missing path, a locked target...) are ordinary answers, and are not registered.           */
/*                                                                                                         */
/* [NOT STOCK] The console registers an error where it is raised, so one that FS handles itself also uses  */
/* up a number; here, only the errors that are replied with do. The context names the place in FS that     */
/* raised the error with a 64-bit hash, which is 0 here.                                                    */

namespace ams::fssrv::emu {

    namespace {

        /* What FS registers: a list of one entry, of type 3. */
        struct ErrorContext {
            u8 type;
            u8 reserved;
            u16 size;
            u32 version;
            u32 location_hash[2];
            u32 filler[10];
        };
        static_assert(sizeof(ErrorContext) == 0x38);

        constexpr ErrorContext MakeErrorContext() {
            ErrorContext context = {
                .type          = 3,
                .reserved      = 0,
                .size          = 0x34,
                .version       = 1,
                .location_hash = {},
                .filler        = {},
            };
            for (size_t i = 0; i < util::size(context.filler); i += 2) {
                context.filler[i + 0] = 0x90ABCDEF;
                context.filler[i + 1] = 0x12345678;
            }
            return context;
        }

        constexpr u32 FsResultModule         = 2;
        constexpr u32 MinimumDescription     = 1000;
        constexpr u32 NumberedResultFlag     = 1u << 31;
        constexpr u32 InvalidErrorDescriptor = 0xFFFFFFFF;

        constinit ::Service g_error_context_writer = {};

        /* IWriterForSystem command 0 (CreateContextRegistrar), then IContextRegistrar command 0 (Complete). */
        u32 RegisterErrorContext(const ErrorContext &context, u32 result) {
            ::Service registrar;
            if (R_FAILED(::ams::Result(serviceDispatch(std::addressof(g_error_context_writer), 0,
                .out_num_objects = 1,
                .out_objects     = std::addressof(registrar),
            )))) {
                return InvalidErrorDescriptor;
            }
            ON_SCOPE_EXIT { serviceClose(std::addressof(registrar)); };

            u32 descriptor = InvalidErrorDescriptor;
            if (R_FAILED(::ams::Result(serviceDispatchInOut(std::addressof(registrar), 0, result, descriptor,
                .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_In },
                .buffers      = { { std::addressof(context), sizeof(context) } },
            )))) {
                return InvalidErrorDescriptor;
            }
            return descriptor;
        }

        /* IWriterForSystem command 1 (CommitContext), sent when the error is replied with. */
        void CommitErrorContext(const ErrorContext &context, u32 descriptor, u32 result, u32 numbered_result) {
            const struct {
                u32 descriptor;
                u32 result;
                u32 numbered_result;
            } in = { descriptor, result, numbered_result };

            static_cast<void>(serviceDispatchIn(std::addressof(g_error_context_writer), 1, in,
                .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_In },
                .buffers      = { { std::addressof(context), sizeof(context) } },
            ));
        }

        Result NumberErrorResult(Result result) {
            /* Leave expected results, those of other modules, and those that have a number already. */
            const u32 value = result.GetValue();
            if (result.GetModule() != FsResultModule || result.GetDescription() < MinimumDescription || (value & NumberedResultFlag) != 0) {
                R_RETURN(result);
            }

            static constexpr ErrorContext Context = MakeErrorContext();
            const u32 descriptor = RegisterErrorContext(Context, value);

            /* A descriptor has 9 bits, and 0 is not one. */
            if (descriptor == 0 || descriptor > 0x1FF) {
                R_RETURN(result);
            }

            const u32 numbered = NumberedResultFlag | (descriptor << 22) | result.GetInnerValue();
            CommitErrorContext(Context, descriptor, value, numbered);
            R_RETURN(result::impl::MakeResult(numbered));
        }

    }

    void InitializeErrorContext() {
        static constinit os::SdkMutex s_mutex;
        std::scoped_lock lk(s_mutex);
        if (serviceIsActive(std::addressof(g_error_context_writer))) {
            return;
        }

        os::NativeHandle handle;
        if (R_FAILED(sm::GetServiceHandle(std::addressof(handle), sm::ServiceName::Encode("ectx:w")))) {
            return;
        }
        serviceCreate(std::addressof(g_error_context_writer), handle);
        ::ams::sf::impl::g_error_reply_hook = NumberErrorResult;
    }

}

#endif
