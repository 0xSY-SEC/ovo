// hwbp.c — 给 ovo 加硬件断点（HWBP），用来在游戏渲染线程执行到指定地址时抓寄存器
//
// 原理：
//   register_user_hw_breakpoint() 把一个 perf_event 挂到目标进程某个 TID 的地址上，
//   设置为 HW_BREAKPOINT_X（执行）/ W（写）/ RW（读写）。
//   命中时回调在中断上下文里被调用，此时 pt_regs 里就是该线程当时的寄存器，
//   相机 Pitch/Yaw、骨骼数据都在这里面。
//
// 与 LV 的 paradise_hwbp 的区别：完全独立实现，只用 Linux 公开的
// <linux/hw_breakpoint.h> / <linux/perf_event.h>。
//
// 命令（扩展 REQ_*）：
//   20 ADD     : level=pid, optval=struct hwbp_req*, 返回 slot
//   21 REMOVE  : level=slot
//   22 STATUS  : level=slot, 返回 hit 次数等
//   23 SETADDR : level=slot, optval=struct hwbp_req*（改地址/类型）
//   24 DUMP    : 取最近一次命中的寄存器快照
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <linux/hw_breakpoint.h>
#include <linux/perf_event.h>
#include <linux/ptrace.h>
#include <linux/sched.h>
#include <linux/sched/task.h>
#include <linux/uaccess.h>
#include <linux/mm.h>
#include <linux/kprobes.h>

#include "hwbp.h"

#define HWBP_MAX_SLOTS   64
#define HWBP_MAX_HITS    16      /* 每个槽位保留最近 16 次命中 */

/* GKI 不导出 register_user_hw_breakpoint，用 kprobe 偷函数指针 */
typedef struct perf_event *(*register_user_hw_breakpoint_fn)(
        struct perf_event_attr *attr,
        perf_overflow_handler_t triggered,
        void *context,
        struct task_struct *task);
typedef void (*unregister_hw_breakpoint_fn)(struct perf_event *bp);

static register_user_hw_breakpoint_fn  fn_register = NULL;
static unregister_hw_breakpoint_fn     fn_unregister = NULL;

static struct kprobe kp_reg = { .symbol_name = "register_user_hw_breakpoint" };
static struct kprobe kp_unreg = { .symbol_name = "unregister_hw_breakpoint" };

static int hwbp_resolve_syms(void)
{
	if (fn_register && fn_unregister)
		return 0;
	if (register_kprobe(&kp_reg))
		return -1;
	fn_register = (register_user_hw_breakpoint_fn)kp_reg.addr;
	unregister_kprobe(&kp_reg);

	if (register_kprobe(&kp_unreg))
		return -1;
	fn_unregister = (unregister_hw_breakpoint_fn)kp_unreg.addr;
	unregister_kprobe(&kp_unreg);

	pr_info("[ovo][hwbp] resolved register=%p unregister=%p\n",
		fn_register, fn_unregister);
	return 0;
}


struct hwbp_slot {
	int             used;
	pid_t           pid;
	pid_t           tid;
	u64             addr;
	int             type;        /* 0=exec 1=write 2=rw */
	int             len;         /* 1/2/4/8 */
	struct perf_event *ev;
	struct task_struct *task;    /* 持有引用 */
	struct hwbp_snap hits[HWBP_MAX_HITS];
	atomic_t        hit_idx;
	atomic_t        hit_total;
	atomic_t        enabled;
	spinlock_t      lock;
};

static struct hwbp_slot g_slot[HWBP_MAX_SLOTS];
static DEFINE_MUTEX(g_hwbp_mutex);

/* 命中回调：中断上下文，绝不能睡眠，只能拷贝寄存器 */
static void hwbp_triggered(struct perf_event *bp,
			   struct perf_sample_data *data,
			   struct pt_regs *regs)
{
	struct hwbp_slot *s = bp->overflow_handler_context;
	int idx;
	unsigned long flags;

	if (!s || !atomic_read(&s->enabled))
		return;

	spin_lock_irqsave(&s->lock, flags);
	idx = atomic_read(&s->hit_idx);
	if (idx >= HWBP_MAX_HITS)
		idx = 0;

	if (regs) {
		int i;
		s->hits[idx].pc = (u64)instruction_pointer(regs);
		for (i = 0; i < 31; i++)
			s->hits[idx].regs[i] = (u64)regs->regs[i];
		s->hits[idx].sp = (u64)regs->sp;
		s->hits[idx].pstate = (u64)regs->pstate;
		s->hits[idx].ts = jiffies;
	}
	atomic_set(&s->hit_idx, idx + 1);
	atomic_inc(&s->hit_total);
	spin_unlock_irqrestore(&s->lock, flags);
}

static struct hwbp_slot *find_free_slot(void)
{
	int i;
	for (i = 0; i < HWBP_MAX_SLOTS; i++)
		if (!g_slot[i].used)
			return &g_slot[i];
	return NULL;
}

static int hwbp_type_to_kernel(int t, int len, struct perf_event_attr *attr)
{
	attr->bp_len = len;
	switch (t) {
	case 0:
		attr->bp_type = HW_BREAKPOINT_X;
		return 0;
	case 1:
		attr->bp_type = HW_BREAKPOINT_W;
		return 0;
	case 2:
		attr->bp_type = HW_BREAKPOINT_RW;
		return 0;
	default:
		return -EINVAL;
	}
}

static int install_slot(struct hwbp_slot *s, const struct hwbp_req *req)
{
	struct perf_event_attr attr;
	struct task_struct *task;
	struct perf_event *ev;
	int ret = 0;

	rcu_read_lock();
	task = pid_task(find_vpid(req->tid), PIDTYPE_PID);
	if (task)
		get_task_struct(task);
	rcu_read_unlock();

	if (!task)
		return -ESRCH;

	memset(&attr, 0, sizeof(attr));
	attr.type = PERF_TYPE_BREAKPOINT;
	attr.size = sizeof(attr);
	attr.disabled = 0;
	attr.sample_period = 1;
	attr.bp_addr = req->addr;
	if (hwbp_type_to_kernel(req->type, req->len, &attr))
		goto err_put;

	if (!fn_register && hwbp_resolve_syms()) {
		pr_err("[ovo][hwbp] cannot resolve hw_breakpoint symbols\n");
		goto err_put;
	}
	ev = fn_register(&attr, hwbp_triggered, s, task);
	if (IS_ERR(ev)) {
		ret = PTR_ERR(ev);
		goto err_put;
	}

	s->pid = req->pid;
	s->tid = req->tid;
	s->addr = req->addr;
	s->type = req->type;
	s->len = req->len;
	s->ev = ev;
	s->task = task;
	s->used = 1;
	atomic_set(&s->hit_idx, 0);
	atomic_set(&s->hit_total, 0);
	atomic_set(&s->enabled, 1);
	spin_lock_init(&s->lock);
	return 0;

err_put:
	put_task_struct(task);
	return ret;
}

static void uninstall_slot(struct hwbp_slot *s)
{
	if (!s->used)
		return;
	atomic_set(&s->enabled, 0);
	if (s->ev && fn_unregister) {
		fn_unregister(s->ev);
		s->ev = NULL;
	}
	if (s->task) {
		put_task_struct(s->task);
		s->task = NULL;
	}
	s->used = 0;
}

int ovo_hwbp_add(pid_t pid, struct hwbp_req __user *ureq)
{
	struct hwbp_req req;
	struct hwbp_slot *s;
	int ret, slot;

	if (copy_from_user(&req, ureq, sizeof(req)))
		return -EFAULT;
	req.pid = pid;

	mutex_lock(&g_hwbp_mutex);
	s = find_free_slot();
	if (!s) {
		mutex_unlock(&g_hwbp_mutex);
		return -ENOSPC;
	}
	slot = (int)(s - g_slot);
	ret = install_slot(s, &req);
	mutex_unlock(&g_hwbp_mutex);

	if (ret)
		return ret;
	pr_info("[ovo][hwbp] add slot=%d tid=%d addr=0x%llx type=%d len=%d\n",
		slot, req.tid, req.addr, req.type, req.len);
	return slot;
}

int ovo_hwbp_remove(int slot)
{
	if (slot < 0 || slot >= HWBP_MAX_SLOTS)
		return -EINVAL;
	mutex_lock(&g_hwbp_mutex);
	uninstall_slot(&g_slot[slot]);
	mutex_unlock(&g_hwbp_mutex);
	pr_info("[ovo][hwbp] remove slot=%d\n", slot);
	return 0;
}

int ovo_hwbp_status(int slot, struct hwbp_status __user *ust)
{
	struct hwbp_status st;

	if (slot < 0 || slot >= HWBP_MAX_SLOTS)
		return -EINVAL;
	memset(&st, 0, sizeof(st));
	mutex_lock(&g_hwbp_mutex);
	st.used = g_slot[slot].used;
	st.pid = g_slot[slot].pid;
	st.tid = g_slot[slot].tid;
	st.addr = g_slot[slot].addr;
	st.type = g_slot[slot].type;
	st.len = g_slot[slot].len;
	st.hit_total = atomic_read(&g_slot[slot].hit_total);
	st.hit_idx = atomic_read(&g_slot[slot].hit_idx);
	mutex_unlock(&g_hwbp_mutex);

	if (copy_to_user(ust, &st, sizeof(st)))
		return -EFAULT;
	return 0;
}

int ovo_hwbp_dump(int slot, int nth, struct hwbp_snap __user *usnap)
{
	struct hwbp_snap tmp;
	int idx;

	if (slot < 0 || slot >= HWBP_MAX_SLOTS)
		return -EINVAL;
	mutex_lock(&g_hwbp_mutex);
	if (!g_slot[slot].used) {
		mutex_unlock(&g_hwbp_mutex);
		return -ENODEV;
	}
	idx = atomic_read(&g_slot[slot].hit_idx);
	if (idx <= 0) {
		mutex_unlock(&g_hwbp_mutex);
		return -EAGAIN;
	}
	if (nth < 0)                       /* 负数 = 取最近一次 */
		nth = (idx - 1) % HWBP_MAX_HITS;
	else
		nth %= HWBP_MAX_HITS;
	memcpy(&tmp, &g_slot[slot].hits[nth], sizeof(tmp));
	mutex_unlock(&g_hwbp_mutex);

	if (copy_to_user(usnap, &tmp, sizeof(tmp)))
		return -EFAULT;
	return 0;
}

int ovo_hwbp_setaddr(int slot, struct hwbp_req __user *ureq)
{
	struct hwbp_req req;
	struct hwbp_slot snap;
	int ret;

	if (slot < 0 || slot >= HWBP_MAX_SLOTS)
		return -EINVAL;
	if (copy_from_user(&req, ureq, sizeof(req)))
		return -EFAULT;

	mutex_lock(&g_hwbp_mutex);
	if (!g_slot[slot].used) {
		mutex_unlock(&g_hwbp_mutex);
		return -ENODEV;
	}
	memcpy(&snap, &g_slot[slot], sizeof(snap));
	uninstall_slot(&g_slot[slot]);
	if (snap.pid)
		req.pid = snap.pid;
	ret = install_slot(&g_slot[slot], &req);
	mutex_unlock(&g_hwbp_mutex);
	return ret;
}

void ovo_hwbp_exit(void)
{
	int i;
	mutex_lock(&g_hwbp_mutex);
	for (i = 0; i < HWBP_MAX_SLOTS; i++)
		uninstall_slot(&g_slot[i]);
	mutex_unlock(&g_hwbp_mutex);
}
