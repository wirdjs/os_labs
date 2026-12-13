#include <linux/bio.h>         /* struct bio, bio_vec, bio_for_each_segment(), bio_endio() */
#include <linux/blkdev.h>      /* gendisk, register_blkdev(), blk_alloc_disk(), add_disk() */
#include <linux/errno.h>       /* Коды ошибок ядра (-EINVAL, -ENOMEM) */
#include <linux/highmem.h>     /* kmap_local_page(), kunmap_local(), flush_dcache_page() */
#include <linux/init.h>        /* Макросы __init и __exit */
#include <linux/kernel.h>      /* pr_info(), pr_err(), snprintf() */
#include <linux/module.h>      /* Базовые макросы модулей, module_param(), MODULE_* */
#include <linux/numa.h>        /* Константа NUMA_NO_NODE */
#include <linux/string.h>      /* memset() */
#include <linux/version.h>     /* LINUX_VERSION_CODE и KERNEL_VERSION() */

#define DEV_NAME "zeroblk"
/* Количество 512-байтовых секторов в одном мегабайте (МиБ) */
#define SECTORS_PER_MIB (1024UL * 1024UL / SECTOR_SIZE)

/* Параметр модуля: размер виртуального диска в МиБ (доступен для чтения в /sys/module/zeroblk/parameters/) */
static unsigned long size_mb = 64;
module_param(size_mb, ulong, 0444);
MODULE_PARM_DESC(size_mb, "Virtual block device size in MiB (default: 64)");

/* Динамически выделенный старший номер (major) устройства */
static int zeroblk_major;
/* Основная структура, описывающая блочное устройство в ядре */
static struct gendisk *zeroblk_disk;

/*
 * Синхронный обработчик запросов ввода-вывода (bio-режим без очередей blk-mq).
 * Вызывается блочным уровнем ядра при каждом обращении к /dev/zeroblk.
 */
static void zeroblk_submit_bio(struct bio *bio)
{
	struct bio_vec bvec;
	struct bvec_iter iter;

	/* Отклоняем любые операции, кроме чтения (запись, discard, flush и т. д.) */
	if (bio_op(bio) != REQ_OP_READ) {
		bio->bi_status = BLK_STS_NOTSUPP;
		bio_endio(bio);
		return;
	}

	/* Проходим по всем фрагментам памяти (сегментам), переданным в запросе bio */
	bio_for_each_segment(bvec, bio, iter) {
		/* Временно отображаем физическую страницу в виртуальное адресное пространство ядра */
		void *addr = kmap_local_page(bvec.bv_page);

		/* Заполняем нулями нужный участок страницы с учётом смещения и длины */
		memset(addr + bvec.bv_offset, 0, bvec.bv_len);

		/* Синхронизируем кэш данных (важно для архитектур с кэшем, чувствительным к алиасингу) */
		flush_dcache_page(bvec.bv_page);

		/* Снимаем временное отображение страницы */
		kunmap_local(addr);
	}

	/* Помечаем запрос как успешно выполненный и уведомляем блочный уровень */
	bio->bi_status = BLK_STS_OK;
	bio_endio(bio);
}

/* Таблица операций блочного устройства */
static const struct block_device_operations zeroblk_fops = {
	.owner = THIS_MODULE,            /* Не даёт выгрузить модуль, пока устройство открыто */
	.submit_bio = zeroblk_submit_bio, /* Назначаем собственный обработчик bio */
};

/* Функция инициализации модуля (вызывается при insmod) */
static int __init zeroblk_init(void)
{
	int ret;

	/* Проверяем корректность заданного размера устройства */
	if (size_mb == 0) {
		pr_err("%s: size_mb must be greater than 0\n", DEV_NAME);
		return -EINVAL;
	}

	/* Регистрируем блочный драйвер; 0 означает автоматическое выделение свободного major-номера */
	zeroblk_major = register_blkdev(0, DEV_NAME);
	if (zeroblk_major < 0) {
		pr_err("%s: failed to register block device (%d)\n",
		       DEV_NAME, zeroblk_major);
		return zeroblk_major;
	}

	/* Выделяем структуру gendisk и настраиваем размер логического и физического секторов */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 9, 0)
	/* В ядрах 6.9+ ограничения очереди передаются сразу в blk_alloc_disk(), а ошибка возвращается через ERR_PTR */
	{
		struct queue_limits lim = {
			.logical_block_size = SECTOR_SIZE,
			.physical_block_size = SECTOR_SIZE,
		};

		zeroblk_disk = blk_alloc_disk(&lim, NUMA_NO_NODE);
		if (IS_ERR(zeroblk_disk)) {
			ret = PTR_ERR(zeroblk_disk);
			goto err_unregister;
		}
	}
#else
	/* В ядрах до 6.9 blk_alloc_disk() возвращает NULL при ошибке, а размеры блоков задаются отдельно */
	zeroblk_disk = blk_alloc_disk(NUMA_NO_NODE);
	if (!zeroblk_disk) {
		ret = -ENOMEM;
		goto err_unregister;
	}
	blk_queue_logical_block_size(zeroblk_disk->queue, SECTOR_SIZE);
	blk_queue_physical_block_size(zeroblk_disk->queue, SECTOR_SIZE);
#endif

	/* Заполняем метаданные блочного устройства */
	zeroblk_disk->major = zeroblk_major;
	zeroblk_disk->first_minor = 0;
	zeroblk_disk->minors = 1;                /* Только одно устройство без разделов */
	zeroblk_disk->flags |= GENHD_FL_NO_PART; /* Отключаем попытку сканировать таблицу разделов */
	zeroblk_disk->fops = &zeroblk_fops;
	snprintf(zeroblk_disk->disk_name, DISK_NAME_LEN, "%s", DEV_NAME); /* Создаст /dev/zeroblk */

	/* Задаём ёмкость диска в 512-байтовых секторах и включаем режим «только чтение» */
	set_capacity(zeroblk_disk, (sector_t)size_mb * SECTORS_PER_MIB);
	set_disk_ro(zeroblk_disk, true);

	/* Регистрируем диск в системе — после этого появляется файл /dev/zeroblk */
	ret = add_disk(zeroblk_disk);
	if (ret) {
		pr_err("%s: add_disk failed (%d)\n", DEV_NAME, ret);
		put_disk(zeroblk_disk);
		goto err_unregister;
	}

	pr_info("%s: loaded (major=%d, size=%lu MiB, read-only)\n",
		DEV_NAME, zeroblk_major, size_mb);
	return 0;

/* Освобождаем старший номер устройства в случае ошибки на одном из этапов инициализации */
err_unregister:
	unregister_blkdev(zeroblk_major, DEV_NAME);
	return ret;
}

/* Функция выгрузки модуля (вызывается при rmmod) */
static void __exit zeroblk_exit(void)
{
	del_gendisk(zeroblk_disk);                /* Удаляем /dev/zeroblk и прекращаем приём запросов */
	put_disk(zeroblk_disk);                   /* Освобождаем память структур gendisk и очереди */
	unregister_blkdev(zeroblk_major, DEV_NAME); /* Возвращаем ядру major-номер */
	pr_info("%s: unloaded\n", DEV_NAME);
}

/* Регистрация точек входа и выхода модуля */
module_init(zeroblk_init);
module_exit(zeroblk_exit);

/* Метаинформация модуля (лицензия GPL обязательна для использования GPL-символов ядра) */
MODULE_LICENSE("GPL");
MODULE_AUTHOR("Student");
MODULE_DESCRIPTION("Read-only block device simulating /dev/zero");
MODULE_VERSION("1.0");