"""Adapt only memory creation in a temporary copy of the counted-log tree."""
from pathlib import Path
import sys

def adapt(file, pairs):
    path = Path(sys.argv[1]) / 'src' / file
    text = path.read_text()
    for old, new in pairs:
        if text.count(old) != 1:
            raise RuntimeError(f'Unsupported counted-log source: {file} {old}')
        text = text.replace(old, new)
    path.write_text('#include "lt_memory.h"\n'+text)

adapt('store.cc', [('''mmap(nullptr, size + OBJECT_LOG_SIZE*sizeof(LogObjectEntry), PROT_READ|PROT_WRITE,
                                   MAP_SHARED, store_fd_, 0)''', 'lt_store_memory(size + OBJECT_LOG_SIZE*sizeof(LogObjectEntry), store_fd_)')])
adapt('client.cc', [('mmap(nullptr,size+bytes,PROT_NONE,MAP_ANONYMOUS|MAP_PRIVATE,-1,0)',
                     'aep_reserve_dram(size+bytes)'),
                    ('MAP_SHARED|MAP_ANONYMOUS|MAP_FIXED,-1,0)==object_log_base_',
                     'MAP_SHARED|MAP_FIXED,survivor_fd,0)==object_log_base_')])
