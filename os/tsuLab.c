#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/timekeeping.h>

#define PROC_NAME "tsulab"
#define SESSION_START_TS 1799600400LL
// 11.01.2027 00:00:00 UTC+7
MODULE_LICENSE("GPL");
MODULE_AUTHOR("Pronin Vladislav");
MODULE_DESCRIPTION("Shows time left until exam session via /proc/tsulab");
MODULE_VERSION("1.0");

static struct proc_dir_entry *proc_entry;

static int tsulab_show(struct seq_file *m, void *v)
{
	time64_t now = ktime_get_real_seconds();
	s64 diff = SESSION_START_TS - now;

	if (diff > 0) {
		s32 rem_day, rem_hour, hours, mins, secs;
		s64 days = div_s64_rem(diff, 86400, &rem_day);

		hours = rem_day / 3600;
		rem_hour = rem_day % 3600;
		mins = rem_hour / 60;
		secs = rem_hour % 60;

		seq_printf(m, "Seconds until exam session: %lld\n", (long long)diff);
		seq_printf(m, "Time remaining: %lld d %02d:%02d:%02d\n",
			   (long long)days, hours, mins, secs);
	} else {
		seq_printf(m, "Exam session has started! Elapsed: %lld seconds\n",
			   (long long)(-diff));
	}

	return 0;
}

static int __init tsulab_init(void)
{
	proc_entry = proc_create_single(PROC_NAME, 0444, NULL, tsulab_show);
	if (!proc_entry) {
		pr_err("Failed to create /proc/%s\n", PROC_NAME);
		return -ENOMEM;
	}

	pr_info("Welcome to the Tomsk State University\n");
	return 0;
}

static void __exit tsulab_exit(void)
{
	proc_remove(proc_entry);
	pr_info("Tomsk State University forever!\n");
}

module_init(tsulab_init);
module_exit(tsulab_exit);