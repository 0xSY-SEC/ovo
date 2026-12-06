import re

p = r'C:/Users/EMonkey/Desktop/PUBG/work/ovo_push/ovo/hwbp.c'
s = open(p, encoding='utf-8').read()

# 1) 加 kallsyms_lookup_name 用 kprobe 偷函数指针
kprobe_helper = '''
/* GKI 不导出 register_user_hw_breakpoint，必须用 kprobe 偷函数指针。
   这个技巧与 kallsyms_lookup_name 的偷法相同。 */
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

	pr_info("[ovo][hwbp] resolved register=%p unregister=%p\\n",
		fn_register, fn_unregister);
	return 0;
}
'''

# 2) 在 install_slot 里用函数指针
old_install = '''	ev = register_user_hw_breakpoint(&attr, hwbp_triggered, s, task);
	if (IS_ERR(ev)) {
		ret = PTR_ERR(ev);
		goto err_put;
	}
'''
new_install = '''	if (!fn_register && hwbp_resolve_syms()) {
		pr_err("[ovo][hwbp] cannot resolve hw_breakpoint symbols\\n");
		goto err_put;
	}
	ev = fn_register(&attr, hwbp_triggered, s, task);
	if (IS_ERR(ev)) {
		ret = PTR_ERR(ev);
		goto err_put;
	}
'''
assert old_install in s, "install_slot pattern not found"
s = s.replace(old_install, new_install, 1)

# 3) 在 uninstall_slot 里用函数指针
old_unreg = '''	if (s->ev) {
		unregister_hw_breakpoint(s->ev);
		s->ev = NULL;
	}
'''
new_unreg = '''	if (s->ev && fn_unregister) {
		fn_unregister(s->ev);
		s->ev = NULL;
	}
'''
assert old_unreg in s, "uninstall pattern not found"
s = s.replace(old_unreg, new_unreg, 1)

# 4) 加 kprobe 头文件
s = s.replace('#include <linux/mm.h>', '#include <linux/mm.h>\n#include <linux/kprobes.h>', 1)

open(p, 'w', encoding='utf-8').write(s)
print("hwbp.c patched with kprobe symbol resolution")
