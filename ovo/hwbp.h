//
// hwbp.h — 硬件断点接口（ovo 模块扩展）
//
#ifndef OVO_HWBP_H
#define OVO_HWBP_H

#ifndef __KERNEL__
#include <stdint.h>
typedef uint64_t u64;
typedef int32_t s32;
#endif

#include <linux/types.h>

/* 新命令号（接在 REMAP_MEMORY=9 之后，跳过 touch 用的 1000+） */
#define REQ_HWBP_ADD      20
#define REQ_HWBP_REMOVE   21
#define REQ_HWBP_STATUS   22
#define REQ_HWBP_SETADDR  23
#define REQ_HWBP_DUMP     24

/* type */
#define HWBP_EXEC   0
#define HWBP_WRITE  1
#define HWBP_RW     2

struct hwbp_req {
	__s32 pid;
	__s32 tid;
	__u64 addr;
	__s32 type;      /* HWBP_EXEC / WRITE / RW */
	__s32 len;       /* 1 / 2 / 4 / 8（EXEC 必须为 4） */
};

struct hwbp_status {
	__s32 used;
	__s32 pid;
	__s32 tid;
	__u64 addr;
	__s32 type;
	__s32 len;
	__s32 hit_total;
	__s32 hit_idx;
};

/* 命中快照：32 个 u64，够装 pc + x0..x30 + sp + pstate */
struct hwbp_snap {
	__u64 pc;
	__u64 regs[31];
	__u64 sp;
	__u64 pstate;
	__u64 ts;
};

#ifdef __KERNEL__
int  ovo_hwbp_add(pid_t pid, struct hwbp_req __user *ureq);
int  ovo_hwbp_remove(int slot);
int  ovo_hwbp_status(int slot, struct hwbp_status __user *ust);
int  ovo_hwbp_dump(int slot, int nth, struct hwbp_snap __user *usnap);
int  ovo_hwbp_setaddr(int slot, struct hwbp_req __user *ureq);
void ovo_hwbp_exit(void);
#endif

#endif /* OVO_HWBP_H */
