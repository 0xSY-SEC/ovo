import re

base = r'C:/Users/EMonkey/Desktop/PUBG/work/ovo_push/ovo/'

# ---- server.c
p = base + 'server.c'
s = open(p, encoding='utf-8').read()
if '#include "hwbp.h"' not in s:
    s = s.replace('#include "server.h"', '#include "server.h"\n#include "hwbp.h"', 1)

# 检查有没有 REMAP_MEMORY 的 case
anchor = None
m = re.search(r'(\tcase REMAP_MEMORY: \{)', s)
if m:
    # 插在 REMAP_MEMORY case 前面
    hwbp_cases = '''		case REQ_HWBP_ADD: {
			ret = ovo_hwbp_add(os->pid, (struct hwbp_req __user *)optval);
			break;
		}
		case REQ_HWBP_REMOVE: {
			ret = ovo_hwbp_remove((int)level);
			break;
		}
		case REQ_HWBP_STATUS: {
			ret = ovo_hwbp_status((int)level, (struct hwbp_status __user *)optval);
			break;
		}
		case REQ_HWBP_SETADDR: {
			ret = ovo_hwbp_setaddr((int)level, (struct hwbp_req __user *)optval);
			break;
		}
		case REQ_HWBP_DUMP: {
			int nth = 0;
			if (optlen) get_user(nth, (int __user *)optlen);
			ret = ovo_hwbp_dump((int)level, nth, (struct hwbp_snap __user *)optval);
			break;
		}
'''
    s = s[:m.start()] + hwbp_cases + s[m.start():]
    print("server.c: inserted before REMAP_MEMORY")
else:
    # 尝试插在 switch 结束前
    m2 = re.search(r'(\tdefault:)', s)
    if m2:
        hwbp_cases = '''		case REQ_HWBP_ADD: {
			ret = ovo_hwbp_add(os->pid, (struct hwbp_req __user *)optval);
			break;
		}
		case REQ_HWBP_REMOVE: {
			ret = ovo_hwbp_remove((int)level);
			break;
		}
		case REQ_HWBP_STATUS: {
			ret = ovo_hwbp_status((int)level, (struct hwbp_status __user *)optval);
			break;
		}
		case REQ_HWBP_SETADDR: {
			ret = ovo_hwbp_setaddr((int)level, (struct hwbp_req __user *)optval);
			break;
		}
		case REQ_HWBP_DUMP: {
			int nth = 0;
			if (optlen) get_user(nth, (int __user *)optlen);
			ret = ovo_hwbp_dump((int)level, nth, (struct hwbp_snap __user *)optval);
			break;
		}
'''
        s = s[:m2.start()] + hwbp_cases + s[m2.start():]
        print("server.c: inserted before default:")
    else:
        print("!! server.c: 没找到 REMAP_MEMORY 也没找到 default:，请手动检查")

open(p, 'w', encoding='utf-8').write(s)

# ---- server.h
p = base + 'server.h'
s = open(p, encoding='utf-8').read()
if 'REQ_HWBP_ADD' not in s:
    s = s.replace('#define REMAP_MEMORY 9', '''#define REMAP_MEMORY 9

/* HWBP（硬件断点）扩展 */
#define REQ_HWBP_ADD      20
#define REQ_HWBP_REMOVE   21
#define REQ_HWBP_STATUS   22
#define REQ_HWBP_SETADDR  23
#define REQ_HWBP_DUMP     24''', 1)
    open(p, 'w', encoding='utf-8').write(s)
    print("server.h patched")

# ---- Makefile
p = base + 'Makefile'
s = open(p, encoding='utf-8').read()
if 'hwbp.o' not in s:
    s = s.replace('addr_pfn_map.o', 'addr_pfn_map.o\n$(MODULE)-objs += hwbp.o', 1)
    open(p, 'w', encoding='utf-8').write(s)
    print("Makefile patched")

# ---- core.c
p = base + 'core.c'
s = open(p, encoding='utf-8').read()
if 'hwbp.h' not in s:
    s = s.replace('#include "addr_pfn_map.h"', '#include "addr_pfn_map.h"\n#include "hwbp.h"', 1)
if 'ovo_hwbp_exit' not in s:
    s = s.replace('    exit_server();', '    ovo_hwbp_exit();\n    exit_server();', 1)
    open(p, 'w', encoding='utf-8').write(s)
    print("core.c patched")

print("--- done ---")
