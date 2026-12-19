#include <linux/atomic.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/random.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/workqueue.h>

#define MOD_NAME "tsuwq"
#define PROC_NAME "tsuwq"

#define MIN_STEPS 3U
#define MAX_STEPS 6U
#define MIN_STEP_MS 1000U
#define MAX_STEP_MS 3000U

#define MAX_JOBS_LIMIT 64U
#define MAX_ACTIVE_LIMIT 16U

/* Параметры очереди и числа работ можно менять при загрузке модуля */
static unsigned int jobs_count = 6;
module_param(jobs_count, uint, 0444);
MODULE_PARM_DESC(jobs_count, "Number of jobs to queue on load (1..64, default: 6)");

static unsigned int max_active = 2;
module_param(max_active, uint, 0444);
MODULE_PARM_DESC(max_active, "Max concurrent jobs in workqueue (1..16, default: 2)");

enum job_state {
	JOB_QUEUED = 0,
	JOB_RUNNING,
	JOB_DONE,
	JOB_CANCELLED,
};

struct tsuwq_job {
	struct work_struct work;
	unsigned int id;
	unsigned int total_steps;
	unsigned int step_ms;
	atomic_t current_step;
	atomic_t state;
};

static struct workqueue_struct *tsuwq_wq;
static struct tsuwq_job *tsuwq_jobs;
static struct proc_dir_entry *tsuwq_proc;
static atomic_t tsuwq_unloading = ATOMIC_INIT(0);

static unsigned int rand_range(unsigned int min_val, unsigned int max_val)
{
	return min_val + (get_random_u32() % (max_val - min_val + 1));
}

static const char *state_to_str(int state)
{
	switch (state) {
	case JOB_QUEUED:
		return "QUEUED";
	case JOB_RUNNING:
		return "RUNNING";
	case JOB_DONE:
		return "COMPLETED";
	case JOB_CANCELLED:
		return "CANCELLED";
	default:
		return "UNKNOWN";
	}
}

/* Обработчик одной длительной работы (выполняется в контексте kworker) */
static void tsuwq_job_handler(struct work_struct *work)
{
	struct tsuwq_job *job = container_of(work, struct tsuwq_job, work);
	unsigned int step;

	/* Не начинаем новую работу из очереди, если уже запущена выгрузка модуля */
	if (atomic_read(&tsuwq_unloading)) {
		atomic_set(&job->state, JOB_CANCELLED);
		pr_info("%s: job #%u cancelled before start (module unloading)\n",
			MOD_NAME, job->id);
		return;
	}

	atomic_set(&job->state, JOB_RUNNING);
	pr_info("%s: job #%u started in thread '%s' (pid=%d): %u steps x %u ms\n",
		MOD_NAME, job->id, current->comm, current->pid,
		job->total_steps, job->step_ms);

	for (step = 1; step <= job->total_steps; step++) {
		atomic_set(&job->current_step, (int)step);
		pr_info("%s: job #%u — step %u/%u (sleeping %u ms)\n",
			MOD_NAME, job->id, step, job->total_steps, job->step_ms);

		/* Сон с освобождением процессора (минимум 1000 мс на этап) */
		msleep(job->step_ms);
	}

	atomic_set(&job->state, JOB_DONE);
	pr_info("%s: job #%u finished (%u/%u steps)\n",
		MOD_NAME, job->id, job->total_steps, job->total_steps);
}

/* Отображение текущего состояния очереди и всех работ в /proc/tsuwq */
static int tsuwq_proc_show(struct seq_file *m, void *v)
{
	unsigned int i;

	seq_printf(m, "Workqueue: %s (max_active=%u, jobs=%u)\n",
		   MOD_NAME, max_active, jobs_count);
	seq_printf(m, "%-4s %-10s %-10s %-10s\n", "ID", "STATE", "PROGRESS", "STEP_MS");

	for (i = 0; i < jobs_count; i++) {
		int st = atomic_read(&tsuwq_jobs[i].state);
		int cur = atomic_read(&tsuwq_jobs[i].current_step);

		seq_printf(m, "#%-3u %-10s %d/%-8u %u\n",
			   tsuwq_jobs[i].id, state_to_str(st),
			   cur, tsuwq_jobs[i].total_steps,
			   tsuwq_jobs[i].step_ms);
	}

	return 0;
}

static int __init tsuwq_init(void)
{
	unsigned int i;

	if (jobs_count == 0 || jobs_count > MAX_JOBS_LIMIT) {
		pr_err("%s: jobs_count must be between 1 and %u\n",
		       MOD_NAME, MAX_JOBS_LIMIT);
		return -EINVAL;
	}

	if (max_active == 0 || max_active > MAX_ACTIVE_LIMIT) {
		pr_err("%s: max_active must be between 1 and %u\n",
		       MOD_NAME, MAX_ACTIVE_LIMIT);
		return -EINVAL;
	}

	atomic_set(&tsuwq_unloading, 0);

	/* Создаём собственную непривязанную к CPU очередь работ с заданным пределом параллелизма */
	tsuwq_wq = alloc_workqueue(MOD_NAME, WQ_UNBOUND, max_active);
	if (!tsuwq_wq) {
		pr_err("%s: failed to allocate workqueue\n", MOD_NAME);
		return -ENOMEM;
	}	

	tsuwq_jobs = kcalloc(jobs_count, sizeof(*tsuwq_jobs), GFP_KERNEL);
	if (!tsuwq_jobs) {
		destroy_workqueue(tsuwq_wq);
		return -ENOMEM;
	}

	for (i = 0; i < jobs_count; i++) {
		tsuwq_jobs[i].id = i + 1;
		tsuwq_jobs[i].total_steps = rand_range(MIN_STEPS, MAX_STEPS);
		tsuwq_jobs[i].step_ms = rand_range(MIN_STEP_MS, MAX_STEP_MS);
		atomic_set(&tsuwq_jobs[i].current_step, 0);
		atomic_set(&tsuwq_jobs[i].state, JOB_QUEUED);
		INIT_WORK(&tsuwq_jobs[i].work, tsuwq_job_handler);
	}

	tsuwq_proc = proc_create_single(PROC_NAME, 0444, NULL, tsuwq_proc_show);
	if (!tsuwq_proc) {
		pr_err("%s: failed to create /proc/%s\n", MOD_NAME, PROC_NAME);
		kfree(tsuwq_jobs);
		destroy_workqueue(tsuwq_wq);
		return -ENOMEM;
	}

	/* Ставим все работы в очередь и сразу возвращаем управление из init */
	for (i = 0; i < jobs_count; i++)
		queue_work(tsuwq_wq, &tsuwq_jobs[i].work);

	pr_info("%s: loaded (max_active=%u, queued %u jobs), init returns immediately\n",
		MOD_NAME, max_active, jobs_count);
	return 0;
}

static void __exit tsuwq_exit(void)
{
	int i;
	unsigned int done_cnt = 0;
	unsigned int cancelled_cnt = 0;

	pr_info("%s: unloading — waiting for running jobs and cancelling queued ones\n",
		MOD_NAME);

	/* 1. Запрещаем запуск новых работ, ещё ожидающих в очереди */
	atomic_set(&tsuwq_unloading, 1); 

	/* 2. Удаляем /proc/tsuwq и дожидаемся завершения активных чтений */
	proc_remove(tsuwq_proc);

	/*
	 * 3. Идём с конца: ожидающие работы снимаются сразу (возвращается true),
	 * а для уже выполняющихся cancel_work_sync() корректно ждёт их окончания.
	 */
	for (i = (int)jobs_count - 1; i >= 0; i--) {
		if (cancel_work_sync(&tsuwq_jobs[i].work)) {
			atomic_set(&tsuwq_jobs[i].state, JOB_CANCELLED);
			pr_info("%s: job #%u cancelled from queue\n",
				MOD_NAME, tsuwq_jobs[i].id);
		}
	}

	/* 4. Уничтожаем очередь (все работы гарантированно завершены или отменены) */
	destroy_workqueue(tsuwq_wq);

	/* 5. Выводим итоговый отчёт по всем работам */
	for (i = 0; i < (int)jobs_count; i++) {
		int st = atomic_read(&tsuwq_jobs[i].state);

		if (st == JOB_DONE) {
			done_cnt++;
			pr_info("%s: report — job #%u: COMPLETED (%d/%u steps)\n",
				MOD_NAME, tsuwq_jobs[i].id,
				atomic_read(&tsuwq_jobs[i].current_step),
				tsuwq_jobs[i].total_steps);
		} else {
			cancelled_cnt++;
			pr_info("%s: report — job #%u: CANCELLED (%d/%u steps)\n",
				MOD_NAME, tsuwq_jobs[i].id,
				atomic_read(&tsuwq_jobs[i].current_step),
				tsuwq_jobs[i].total_steps);
		}
	}

	/* 6. Освобождаем память только после полного останова всех работ и /proc */
	kfree(tsuwq_jobs);

	pr_info("%s: unloaded (completed=%u, cancelled=%u, total=%u)\n",
		MOD_NAME, done_cnt, cancelled_cnt, jobs_count);
}

module_init(tsuwq_init);
module_exit(tsuwq_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("TSU Student");
MODULE_DESCRIPTION("Long-running multi-stage jobs in Linux kernel workqueue");
MODULE_VERSION("1.0");