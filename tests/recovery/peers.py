import hashlib
import subprocess
import sys
import tarfile
from pathlib import Path

cache, build = map(Path, sys.argv[1:3])
cache.mkdir(parents=True, exist_ok=True)


def fetch(repo, rev, sha, name, dirs):
    archive = cache / (rev + ".tar.gz")
    if not archive.exists():
        url = f"https://codeload.github.com/{repo}/tar.gz/{rev}"
        tmp = build / (name + ".tar.gz")
        subprocess.run(["curl", "-fsSL", "--retry", "3", "-o", tmp, url], check=True)
        if hashlib.sha256(tmp.read_bytes()).hexdigest() != sha:
            raise ValueError(repo)
        tmp.replace(archive)
    if hashlib.sha256(archive.read_bytes()).hexdigest() != sha:
        raise ValueError(archive)
    root = build / name
    with tarfile.open(archive) as src:
        for item in src:
            parts = Path(item.name).parts
            if len(parts) == 3 and parts[1] in dirs and item.isfile():
                path = root.joinpath(*parts[1:])
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(src.extractfile(item).read())
    return root


def edit(path, *pairs):
    text = path.read_text()
    for old, new in pairs:
        if old not in text:
            raise ValueError((path, old))
        text = text.replace(old, new)
    path.write_text(text)


cxl = fetch("hhyx/CXL-SHM", "0ae5ed7d073436eeaad331c05971874cc29a9889",
            "29b79e8d5a01d1b88d7b952f50b20dd075f6f9f93cf15adc73c39c2acf058127", "cxl", ("include", "src"))
lt = fetch("danyangz/lightning", "b969467e1bd79fcedabdc4e30fd86d69eb7025b6",
           "4629e0301427058040731941c6bf44b7b0687e75635677aad0931c451448448c",
           "lightning", ("inc", "src"))

cas = "refed->ref_info.compare_exchange_weak(ref_info, new_ref_info)"
edit(cxl / "include/cxlmalloc-internal.h",
     ('# define FLUSH(addr) asm volatile ("clwb (%0)" :: "r"(addr))',
      '''extern thread_local unsigned long clwbs;
# define FLUSH(addr) do { asm volatile ("clwb (%0)" :: "r"(addr)); ++clwbs; } while(0)'''))
edit(cxl / "src/cxl_shm.cpp",
     ('#include "cxlmalloc-internal.h"', 'thread_local unsigned long clwbs, tries, failures;\n#include "cxlmalloc-internal.h"'),
     ("        ref_info = refed->ref_info;", "        ++tries;\n        ref_info = refed->ref_info;"),
     (cas, cas + " && (++failures, true)"))
edit(cxl / "src/alloc.cpp",
     ("void cxl_shm::cxl_free(", "unsigned long private_frees;\nvoid cxl_shm::cxl_free("),
     ("page->used--;", "page->used--;\n        if (!special) ++private_frees;"))
edit(cxl / "src/recovery.cpp",
     ("void monitor::recovery_unlink_reference(",
      "unsigned long rec_fail, unlinks, retained, cas_tries, remote_free;\nvoid monitor::recovery_unlink_reference("),
     ("        ref_info = refed->ref_info;", "        ++cas_tries;\n        ref_info = refed->ref_info;"),
     (cas, cas + " && (++rec_fail, true)"),
     ("    _ref = 0;", "    ++unlinks;\n    retained += ref_info_cnt > 1;\n    _ref = 0;"),
     ("if(segment->thread_id != tls_id)\n    {", "if(segment->thread_id != tls_id)\n    {\n        ++remote_free;"))

inc, src = lt / "inc", lt / "src"
edit(inc / "memory.h", ("MINIMAL_BLOCK_SIZE_LOG 10", "MINIMAL_BLOCK_SIZE_LOG 9"),
     ("MAX_NUM_OBJECTS 100000", "MAX_NUM_OBJECTS 8050000"))
edit(inc / "malloc.h", ("#define MALLOC_H", "#define MALLOC_H\n#include <cstdint>"))
edit(inc / "object_log.h", ("OBJECT_LOG_SIZE 1048576", "OBJECT_LOG_SIZE 4194304"),
     ("bool in_use;", "uint64_t in_use;"))
edit(inc / "client.h", ("int size_;", "size_t size_;"),
     ("public:", "public:\n  LightningClient(uint8_t *, size_t, int);\n  void ExitGet(uint64_t, long long *, long long);"))
edit(inc / "store.h", ("private:", "public:"), ("int size_;", "size_t size_;"),
     ("&unix_socket, int size", "&unix_socket, size_t size"),
     ("#include <string>", "#include <string>\n#include <unordered_set>"))
edit(src / "malloc.cc", ("free_list_head[index] > 0", "free_list_head[index] >= 0"),
     ("while (cur_size > block_size * 2)", "while (cur_size > block_size * 2 && size_index < MAXIMUM_BLOCK_SIZE_LOG)"),
     ("i <= 32;", "i < 32;"))
edit(src / "log_disk.cc", ("log_fd_ = shm_open(pid_str.c_str(), O_CREAT | O_RDWR, 0666);",
                          "extern int undo_fd;\n  log_fd_ = undo_fd;"))
edit(src / "object_log.cc",
     ("ObjectLog::ObjectLog(", "int log_capacity;\nObjectLog::ObjectLog("),
     ("OBJECT_LOG_SIZE", "log_capacity"),
     ("if (find_object(object_id) >= 0) {", """auto ix = find_object(object_id);
  if (ix >= 0) {
    auto *entries = (LogObjectEntry *)object_log_base_;
    disk_->Write(object_log_offset_ + ix * sizeof(LogObjectEntry) + 8, entries[ix].in_use + 1);"""),
     ("  erase_object(object_id);", "  if (count == 1) erase_object(object_id);"),
     ("  disk_->Write(object_log_offset_ + index * sizeof(LogObjectEntry) + 8, false);",
      """  auto count = ((LogObjectEntry *)object_log_base_)[index].in_use;
  disk_->Write(object_log_offset_ + index * sizeof(LogObjectEntry) + 8, count - 1);"""))

sleep = ("nanosleep((const struct timespec[]){{0, 0L}}, NULL);",
         "static const timespec zero{}; nanosleep(&zero, nullptr);")
edit(src / "client.cc", sleep,
     ("int LightningClient::Release(", "unsigned long private_frees;\nint LightningClient::Release("),
     ("    allocator_->FreeShared(object_entry->offset);",
      "    allocator_->FreeShared(object_entry->offset);\n    ++private_frees;"))
edit(src / "store.cc", sleep, ("int main()", "int unused_server_main()"),
     ("&unix_socket, int size", "&unix_socket, size_t size"),
     ("shm_open(name, O_CREAT | O_RDWR, 0666)", 'memfd_create("lightning", 0)'),
     ("shm_unlink(name);", ""), ("int num_mpk_pages", "size_t num_mpk_pages"),
     ("ftruncate(store_fd_, size)", "ftruncate(store_fd_, size + OBJECT_LOG_SIZE * sizeof(LogObjectEntry))"),
     ("""mmap((void *)0xabcd000, size, PROT_WRITE,
                                   MAP_SHARED | MAP_FIXED, store_fd_, 0)""",
      "lt_store_memory(size + OBJECT_LOG_SIZE * sizeof(LogObjectEntry), store_fd_)"),
     ("int LightningStore::release_object(", """extern long long mono(), lock_start, lock_end;
unsigned long releases, frees, replayed;
int LightningStore::release_object("""),
     ("  object_entry->ref_count--;", "  ++releases;\n  object_entry->ref_count--;"),
     ("    allocator_->FreeSharedNoLog(", "    ++frees;\n    allocator_->FreeSharedNoLog("),
     ("        *ptr = entry->value;", """        assert(*ptr == entry->value + 1);
        *ptr = entry->value;
        ++replayed;"""),
     ("  LogObjectEntry *objects = (LogObjectEntry *)object_log;",
      "  lock_start = mono();\n  LogObjectEntry *objects = (LogObjectEntry *)object_log;"),
     ("      release_object(objects[i].object_id);",
      "      for (uint64_t j = 0; j < objects[i].in_use; j++) release_object(objects[i].object_id);"),
     ("  store_header_->lock_flag = 0;", "  lock_end = mono();\n  store_header_->lock_flag = 0;"))
