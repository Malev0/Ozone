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
#if defined(AMS_OUNCE_BOOT_INSTALL_TITLES)
#include <stratosphere.hpp>
#include <switch/services/ns.h>

/* Registers the titles that ounce/tools/nand_install.py put on the NAND. USER:/Contents/pending holds */
/* a manifest (json) per title, a .tik and .cert per ticket, and the NCAs in pending/nca. The NCAs    */
/* move to registered only once ncm knows their content meta: ns deletes registered contents that no  */
/* content meta refers to when it starts. Each manifest's content meta goes to ncm (BuiltInUser), the tickets to    */
/* es, and the application record to ns, as an installer on the console does after the data is      */
/* written. Finished files move to pending/done, so running again does nothing.                      */
/* A "<application id>.remove" there makes ns delete that application, before any install.     */
namespace ams::boot {

    void *Allocate(size_t size);
    void Deallocate(void *p, size_t size);

}

namespace ams::boot::install_titles {

    namespace {

        constexpr const char MountName[]  = "@instpend";
        constexpr const char PendingDir[] = "@instpend:/Contents/pending";
        constexpr const char NcaDir[]     = "@instpend:/Contents/pending/nca";
        constexpr const char RegDir[]     = "@instpend:/Contents/registered";
        constexpr const char DoneDir[]    = "@instpend:/Contents/pending/done";

        constexpr size_t ManifestSizeMax = 24_KB;
        constexpr size_t TicketSizeMax   = 0x800;
        constexpr size_t CertSizeMax     = 0x1000;
        constexpr size_t MaxManifests    = 16;
        constexpr size_t MaxKeysPerApp   = MaxManifests;
        constexpr size_t MaxApps         = MaxManifests;

        alignas(os::ThreadStackAlignment) constinit u8 g_thread_stack[0x8000];
        constinit os::ThreadType g_thread;

        void Report(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
        void Report(const char *fmt, ...) {
            char line[0xA0];
            std::va_list vl;
            va_start(vl, fmt);
            const int len = util::TVSNPrintf(line, sizeof(line), fmt, vl);
            va_end(vl);
            static_cast<void>(svc::OutputDebugString(line, std::min<size_t>(len, sizeof(line) - 1)));
        }

        /* ---- Manifest (strict reader for what nand_install.py writes). ---- */
        struct Manifest {
            u64 title_id;
            u32 version;
            u8 meta_type;
            ncm::ContentId meta_content_id;
            u64 meta_size;
            u8 *cnmt;
            size_t cnmt_size;
            char rights_id[33];
            char file_stem[0x40];
        };

        /* Finds `"name"` as a key and returns the text after its colon, or nullptr. */
        const char *FindValue(const char *json, const char *name) {
            char key[0x40];
            util::TSNPrintf(key, sizeof(key), "\"%s\"", name);
            const char *p = std::strstr(json, key);
            if (p == nullptr) { return nullptr; }
            p += std::strlen(key);
            while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') { ++p; }
            if (*p != ':') { return nullptr; }
            ++p;
            while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') { ++p; }
            return p;
        }

        bool ReadString(char *dst, size_t dst_size, const char *p) {
            if (p == nullptr || *p != '"') { return false; }
            ++p;
            size_t len = 0;
            while (*p != 0 && *p != '"') {
                if (*p == '\\' || len + 1 >= dst_size) { return false; }
                dst[len++] = *p++;
            }
            dst[len] = 0;
            return *p == '"';
        }

        bool ReadNumber(u64 *out, const char *p) {
            if (p == nullptr || *p < '0' || *p > '9') { return false; }
            u64 v = 0;
            while (*p >= '0' && *p <= '9') { v = v * 10 + (*p++ - '0'); }
            *out = v;
            return true;
        }

        int HexValue(char c) {
            if ('0' <= c && c <= '9') { return c - '0'; }
            if ('a' <= c && c <= 'f') { return c - 'a' + 10; }
            if ('A' <= c && c <= 'F') { return c - 'A' + 10; }
            return -1;
        }

        bool ParseHex(void *dst, size_t bytes, const char *hex) {
            if (std::strlen(hex) != bytes * 2) { return false; }
            for (size_t i = 0; i < bytes; ++i) {
                const int a = HexValue(hex[2 * i]), b = HexValue(hex[2 * i + 1]);
                if (a < 0 || b < 0) { return false; }
                static_cast<u8 *>(dst)[i] = static_cast<u8>((a << 4) | b);
            }
            return true;
        }

        int Base64Value(char c) {
            if ('A' <= c && c <= 'Z') { return c - 'A'; }
            if ('a' <= c && c <= 'z') { return c - 'a' + 26; }
            if ('0' <= c && c <= '9') { return c - '0' + 52; }
            if (c == '+') { return 62; }
            if (c == '/') { return 63; }
            return -1;
        }

        /* Decodes a quoted base64 value into dst, returns the size or -1. */
        s64 DecodeBase64(u8 *dst, size_t dst_size, const char *p) {
            if (p == nullptr || *p != '"') { return -1; }
            ++p;
            size_t out = 0;
            u32 acc = 0;
            int bits = 0;
            while (*p != 0 && *p != '"' && *p != '=') {
                const int v = Base64Value(*p++);
                if (v < 0) { return -1; }
                acc = (acc << 6) | static_cast<u32>(v);
                bits += 6;
                if (bits >= 8) {
                    bits -= 8;
                    if (out >= dst_size) { return -1; }
                    dst[out++] = static_cast<u8>((acc >> bits) & 0xFF);
                }
            }
            return static_cast<s64>(out);
        }

        bool ParseManifest(Manifest *out, char *json, u8 *cnmt_buffer, size_t cnmt_buffer_size) {
            char text[0x80];
            u64 number;

            if (!ReadString(text, sizeof(text), FindValue(json, "title_id")) || std::strlen(text) != 16) { return false; }
            out->title_id = 0;
            for (const char *c = text; *c != 0; ++c) {
                const int v = HexValue(*c);
                if (v < 0) { return false; }
                out->title_id = (out->title_id << 4) | static_cast<u64>(v);
            }

            if (!ReadNumber(std::addressof(number), FindValue(json, "version"))) { return false; }
            out->version = static_cast<u32>(number);
            if (!ReadNumber(std::addressof(number), FindValue(json, "meta_type"))) { return false; }
            out->meta_type = static_cast<u8>(number);

            if (!ReadString(text, sizeof(text), FindValue(json, "meta_content_id")) || !ParseHex(out->meta_content_id.uuid.data, sizeof(out->meta_content_id.uuid.data), text)) { return false; }

            /* The first entry of content_infos is the meta content. */
            const char *infos = FindValue(json, "content_infos");
            if (infos == nullptr) { return false; }
            const char *size_value = FindValue(infos, "size");
            if (!ReadNumber(std::addressof(out->meta_size), size_value)) { return false; }

            out->rights_id[0] = 0;
            const char *rights = FindValue(json, "rights_id");
            if (rights != nullptr && *rights == '"') {
                if (!ReadString(out->rights_id, sizeof(out->rights_id), rights)) { return false; }
            }

            const s64 cnmt_size = DecodeBase64(cnmt_buffer, cnmt_buffer_size, FindValue(json, "content_meta_b64"));
            if (cnmt_size <= 0) { return false; }
            out->cnmt = cnmt_buffer;
            out->cnmt_size = static_cast<size_t>(cnmt_size);
            return true;
        }

        /* ---- File helpers. ---- */
        Result ReadWholeFile(size_t *out_size, void *dst, size_t dst_size, const char *path) {
            fs::FileHandle file;
            R_TRY(fs::OpenFile(std::addressof(file), path, fs::OpenMode_Read));
            ON_SCOPE_EXIT { fs::CloseFile(file); };

            s64 size;
            R_TRY(fs::GetFileSize(std::addressof(size), file));
            R_UNLESS(static_cast<size_t>(size) < dst_size, fs::ResultTooLongPath());
            R_TRY(fs::ReadFile(file, 0, dst, static_cast<size_t>(size)));
            *out_size = static_cast<size_t>(size);
            R_SUCCEED();
        }

        /* Moves a content from pending/nca to where ncm keeps it (registered/<first SHA-256 byte>/<id>.nca). */
        Result MoveContent(const ncm::ContentId &id) {
            const auto name = ncm::GetContentIdString(id);

            u8 hash[crypto::Sha256Generator::HashSize];
            crypto::GenerateSha256(hash, sizeof(hash), std::addressof(id), sizeof(id));

            char from[0x100], dir[0x100], to[0x100];
            util::TSNPrintf(from, sizeof(from), "%s/%s.nca", NcaDir, name.data);
            util::TSNPrintf(dir, sizeof(dir), "%s/%08X", RegDir, hash[0]);
            util::TSNPrintf(to, sizeof(to), "%s/%s.nca", dir, name.data);

            /* Not staged: moved by an earlier run, or left out of the package. */
            fs::DirectoryEntryType type;
            R_SUCCEED_IF(R_FAILED(fs::GetEntryType(std::addressof(type), from)));

            static_cast<void>(fs::CreateDirectory(RegDir));
            static_cast<void>(fs::CreateDirectory(dir));

            /* Contents of 4 GiB or more are directories of parts. */
            if (type == fs::DirectoryEntryType_Directory) {
                R_RETURN(fs::RenameDirectory(from, to));
            }
            R_RETURN(fs::RenameFile(from, to));
        }

        /* ---- es and ns, raw (libnx has no es wrapper). ---- */
        constinit ::Service g_es = {};
        constinit ::Service g_ns_manager = {};

        Result ImportTicket(const void *ticket, size_t ticket_size, const void *cert, size_t cert_size) {
            return serviceDispatch(std::addressof(g_es), 1,
                .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_In, SfBufferAttr_HipcMapAlias | SfBufferAttr_In },
                .buffers = { { ticket, ticket_size }, { cert, cert_size } },
            );
        }

        /* ContentStorageRecord, as ns takes it. */
        struct ContentStorageRecord {
            ncm::ContentMetaKey key;
            u8 storage_id;
            u8 padding[7];
        };
        static_assert(sizeof(ContentStorageRecord) == 0x18);

        Result PushApplicationRecord(u64 application_id, const ContentStorageRecord *records, size_t count) {
            /* ns:am2 IApplicationManagerInterface command 16: event type, application id; the records in a buffer. */
            const struct { u8 event; u8 pad[7]; u64 application_id; } in = { 3 /* installed */, {}, application_id };
            return serviceDispatchIn(std::addressof(g_ns_manager), 16, in,
                .buffer_attrs = { SfBufferAttr_HipcMapAlias | SfBufferAttr_In },
                .buffers = { { records, count * sizeof(ContentStorageRecord) } },
            );
        }

        /* Applications by the id of their application. */
        struct AppRecords {
            u64 application_id;
            size_t count;
            ContentStorageRecord records[MaxKeysPerApp];
        };

        u64 GetApplicationId(u64 title_id, u8 meta_type) {
            switch (meta_type) {
                case 0x80: return title_id;                          /* Application */
                case 0x81: return (title_id - 0x800) & ~0xFFFul;     /* Patch */
                case 0x82: return (title_id - 0x1000) & ~0xFFFul;    /* AddOnContent */
                default:   return 0;
            }
        }

        /* The id at the start of a file name of 16 hexadecimal digits and more. */
        bool ParseIdOfName(u64 *out, const char *name) {
            u64 id = 0;
            for (size_t i = 0; i < 16; ++i) {
                const int v = HexValue(name[i]);
                if (v < 0) { return false; }
                id = (id << 4) | static_cast<u64>(v);
            }
            *out = id;
            return true;
        }

        /* Finds a file in a directory whose name Accept takes. */
        template<typename F>
        bool FindFile(char *out, size_t out_size, const char *directory, F Accept) {
            fs::DirectoryHandle dir;
            if (R_FAILED(fs::OpenDirectory(std::addressof(dir), directory, fs::OpenDirectoryMode_File))) { return false; }
            ON_SCOPE_EXIT { fs::CloseDirectory(dir); };

            fs::DirectoryEntry entry;
            s64 count;
            while (R_SUCCEEDED(fs::ReadDirectory(std::addressof(count), std::addressof(entry), dir, 1)) && count == 1) {
                if (Accept(entry.name)) {
                    util::TSNPrintf(out, out_size, "%s/%s", directory, entry.name);
                    return true;
                }
            }
            return false;
        }

        void RemoveApplications() {
            char path[0x100];
            u64 application_id = 0, last_id = 0;
            while (FindFile(path, sizeof(path), PendingDir, [&](const char *name) {
                /* In ascending order, so that one that fails is not tried again. */
                u64 id;
                return std::strlen(name) == 23 && std::strcmp(name + 16, ".remove") == 0 && ParseIdOfName(std::addressof(id), name) && id > last_id && (application_id = id, true);
            })) {
                last_id = application_id;

                Result res = nsInitialize();
                if (R_SUCCEEDED(res)) { res = nsDeleteApplicationCompletely(application_id); }
                Report("[install_titles] removing %016lx: 0x%x\n", application_id, res.GetValue());
                if (R_FAILED(res)) { continue; }

                static_cast<void>(fs::DeleteFile(path));
                /* Its manifests, and those of its update and additional contents. */
                while (FindFile(path, sizeof(path), DoneDir, [&](const char *name) {
                    u64 id;
                    if (!ParseIdOfName(std::addressof(id), name)) { return false; }
                    id &= ~UINT64_C(0xFFF);
                    return id == application_id || id == application_id + 0x1000;
                })) {
                    if (R_FAILED(fs::DeleteFile(path))) { break; }
                }
            }
        }

        void InstallAll() {
            fs::SetAllocator(boot::Allocate, boot::Deallocate);
            fs::SetEnabledAutoAbort(false);

            if (R_FAILED(fs::MountBis(MountName, fs::BisPartitionId::User))) {
                Report("[install_titles] cannot mount USER\n");
                return;
            }
            ON_SCOPE_EXIT { fs::Unmount(MountName); };

            RemoveApplications();

            /* Collect the manifests. */
            fs::DirectoryHandle dir;
            if (R_FAILED(fs::OpenDirectory(std::addressof(dir), PendingDir, fs::OpenDirectoryMode_File))) {
                Report("[install_titles] nothing pending\n");
                return;
            }
            char (*names)[0x40] = static_cast<char (*)[0x40]>(boot::Allocate(MaxManifests * 0x40));
            size_t name_count = 0;
            if (names == nullptr) { fs::CloseDirectory(dir); return; }
            {
                fs::DirectoryEntry entry;
                s64 count;
                while (R_SUCCEEDED(fs::ReadDirectory(std::addressof(count), std::addressof(entry), dir, 1)) && count == 1 && name_count < MaxManifests) {
                    const size_t len = std::strlen(entry.name);
                    if (len > 5 && len < 0x40 && std::strcmp(entry.name + len - 5, ".json") == 0) {
                        util::Strlcpy<char>(names[name_count++], entry.name, 0x40);
                    }
                }
            }
            fs::CloseDirectory(dir);
            ON_SCOPE_EXIT { boot::Deallocate(names, MaxManifests * 0x40); };

            if (name_count == 0) {
                Report("[install_titles] nothing pending\n");
                return;
            }

            ncm::Initialize();
            ncm::ContentMetaDatabase db;
            /* ncm activates BuiltInUser itself; it may still be coming up. */
            Result res = ncm::ResultBuiltInUserContentMetaDatabaseNotActive();
            for (int i = 0; i < 120 && R_FAILED(res); ++i) {
                res = ncm::OpenContentMetaDatabase(std::addressof(db), ncm::StorageId::BuiltInUser);
                if (R_FAILED(res)) { os::SleepThread(TimeSpan::FromMilliSeconds(500)); }
            }
            if (R_FAILED(res)) {
                Report("[install_titles] ncm BuiltInUser database unavailable: 0x%x\n", res.GetValue());
                return;
            }

            /* sm answers these once the service is registered. */
            const bool have_es = R_SUCCEEDED(smGetService(std::addressof(g_es), "es"));
            const bool have_ns = R_SUCCEEDED(nsInitialize()) && R_SUCCEEDED(nsGetApplicationManagerInterface(std::addressof(g_ns_manager)));
            if (!have_es) { Report("[install_titles] es not available, tickets are not imported\n"); }
            if (!have_ns) { Report("[install_titles] ns not available, application records are not pushed\n"); }

            auto *json = static_cast<char *>(boot::Allocate(ManifestSizeMax));
            auto *cnmt = static_cast<u8 *>(boot::Allocate(ManifestSizeMax));
            auto *tik  = static_cast<u8 *>(boot::Allocate(TicketSizeMax));
            auto *cert = static_cast<u8 *>(boot::Allocate(CertSizeMax));
            auto *apps = static_cast<AppRecords *>(boot::Allocate(sizeof(AppRecords) * MaxApps));
            size_t app_count = 0;
            bool ok = json != nullptr && cnmt != nullptr && tik != nullptr && cert != nullptr && apps != nullptr;
            ON_SCOPE_EXIT {
                if (json) { boot::Deallocate(json, ManifestSizeMax); }
                if (cnmt) { boot::Deallocate(cnmt, ManifestSizeMax); }
                if (tik)  { boot::Deallocate(tik, TicketSizeMax); }
                if (cert) { boot::Deallocate(cert, CertSizeMax); }
                if (apps) { boot::Deallocate(apps, sizeof(AppRecords) * MaxApps); }
            };
            if (!ok) { return; }

            static_cast<void>(fs::CreateDirectory(DoneDir));

            /* Titles whose parts all succeeded; their files move at the end. */
            bool done[MaxManifests] = {};
            for (size_t i = 0; i < name_count; ++i) {
                char path[0x100];
                util::TSNPrintf(path, sizeof(path), "%s/%s", PendingDir, names[i]);

                size_t size;
                if (R_FAILED(ReadWholeFile(std::addressof(size), json, ManifestSizeMax - 1, path))) {
                    Report("[install_titles] cannot read %s\n", names[i]);
                    continue;
                }
                json[size] = 0;

                Manifest m = {};
                if (!ParseManifest(std::addressof(m), json, cnmt, ManifestSizeMax)) {
                    Report("[install_titles] %s is not a manifest this installer understands\n", names[i]);
                    continue;
                }

                /* Content meta. */
                ncm::PackagedContentMetaReader reader(m.cnmt, m.cnmt_size);
                const ncm::ContentMetaKey key = reader.GetKey();
                bool has = false;
                if (R_SUCCEEDED(db.Has(std::addressof(has), key)) && has) {
                    Report("[install_titles] %016lx v%u already registered\n", key.id, key.version);
                } else {
                    const size_t converted_size = reader.CalculateConvertContentMetaSize();
                    void *converted = boot::Allocate(converted_size);
                    if (converted == nullptr) { continue; }
                    ON_SCOPE_EXIT { boot::Deallocate(converted, converted_size); };

                    reader.ConvertToContentMeta(converted, converted_size, ncm::ContentInfo::Make(m.meta_content_id, m.meta_size, fs::ContentAttributes_None, ncm::ContentType::Meta));
                    if (R_FAILED(res = db.Set(key, converted, converted_size)) || R_FAILED(res = db.Commit())) {
                        Report("[install_titles] registering %016lx failed: 0x%x\n", key.id, res.GetValue());
                        continue;
                    }
                    Report("[install_titles] registered %016lx v%u\n", key.id, key.version);
                }

                /* Contents. */
                bool contents_ok = true;
                const auto Move = [&](const ncm::ContentId &id) {
                    if (R_FAILED(res = MoveContent(id))) {
                        Report("[install_titles] cannot move %s.nca: 0x%x\n", ncm::GetContentIdString(id).data, res.GetValue());
                        contents_ok = false;
                    }
                };
                Move(m.meta_content_id);
                for (size_t c = 0; c < reader.GetContentCount(); ++c) {
                    Move(reader.GetContentInfo(c)->GetId());
                }

                /* Ticket. */
                bool ticket_ok = true;
                if (m.rights_id[0] != 0 && have_es) {
                    size_t tik_size = 0, cert_size = 0;
                    char tik_path[0x100], cert_path[0x100];
                    util::TSNPrintf(tik_path, sizeof(tik_path), "%s/%s.tik", PendingDir, m.rights_id);
                    util::TSNPrintf(cert_path, sizeof(cert_path), "%s/%s.cert", PendingDir, m.rights_id);
                    if (R_SUCCEEDED(ReadWholeFile(std::addressof(tik_size), tik, TicketSizeMax, tik_path))) {
                        if (R_FAILED(ReadWholeFile(std::addressof(cert_size), cert, CertSizeMax, cert_path))) { cert_size = 0; }
                        res = ImportTicket(tik, tik_size, cert, cert_size);
                        /* An already imported ticket is not an error worth stopping for. */
                        Report("[install_titles] ticket %s: 0x%x\n", m.rights_id, res.GetValue());
                    } else {
                        /* Already moved by an earlier run. */
                    }
                } else if (m.rights_id[0] != 0) {
                    ticket_ok = false;
                }

                /* Application record. */
                const u64 application_id = GetApplicationId(key.id, static_cast<u8>(key.type));
                if (application_id != 0) {
                    AppRecords *app = nullptr;
                    for (size_t a = 0; a < app_count; ++a) {
                        if (apps[a].application_id == application_id) { app = std::addressof(apps[a]); }
                    }
                    if (app == nullptr && app_count < MaxApps) {
                        app = std::addressof(apps[app_count++]);
                        app->application_id = application_id;
                        app->count = 0;
                    }
                    if (app != nullptr && app->count < MaxKeysPerApp) {
                        std::memset(std::addressof(app->records[app->count]), 0, sizeof(ContentStorageRecord));
                        app->records[app->count].key = key;
                        app->records[app->count].storage_id = static_cast<u8>(ncm::StorageId::BuiltInUser);
                        ++app->count;
                    }
                }

                done[i] = contents_ok && ticket_ok && have_ns;
                static_cast<void>(m);
            }

            bool pushed = have_ns;
            if (have_ns) {
                for (size_t a = 0; a < app_count; ++a) {
                    res = PushApplicationRecord(apps[a].application_id, apps[a].records, apps[a].count);
                    Report("[install_titles] application record %016lx (%u entries): 0x%x\n", apps[a].application_id, static_cast<u32>(apps[a].count), res.GetValue());
                    pushed = pushed && R_SUCCEEDED(res);
                }
            }

            /* Done: move the manifests and their tickets. */
            for (size_t i = 0; i < name_count; ++i) {
                if (!(done[i] && pushed)) { continue; }

                char from[0x100], to[0x100];
                util::TSNPrintf(from, sizeof(from), "%s/%s", PendingDir, names[i]);
                util::TSNPrintf(to, sizeof(to), "%s/%s", DoneDir, names[i]);
                static_cast<void>(fs::DeleteFile(to));
                if (R_FAILED(fs::RenameFile(from, to))) {
                    Report("[install_titles] cannot move %s\n", names[i]);
                }
            }
            Report("[install_titles] finished\n");
        }

        void ThreadFunction(void *) {
            InstallAll();
        }

    }

    void Start() {
        if (R_SUCCEEDED(os::CreateThread(std::addressof(g_thread), ThreadFunction, nullptr, g_thread_stack, sizeof(g_thread_stack), os::GetThreadCurrentPriority(os::GetCurrentThread())))) {
            os::SetThreadNamePointer(std::addressof(g_thread), "InstallTitles");
            os::StartThread(std::addressof(g_thread));
        }
    }

    void Wait() {
        os::WaitThread(std::addressof(g_thread));
    }

}
#endif
