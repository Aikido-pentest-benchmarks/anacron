/*
    Anacron - run commands periodically
    Copyright (C) 1998  Itai Tzur <itzur@actcom.co.il>
    Copyright (C) 1999  Sean 'Shaleh' Perry <shaleh@debian.org>
    Copyright (C) 2004  Pascal Hakim <pasc@redellipse.net>

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program; if not, write to the Free Software
    Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA

    The GNU General Public License can also be found in the file
    `COPYING' that comes with the Anacron source distribution.
*/

#ifndef _ANACRON_GLOBAL_H
#define _ANACRON_GLOBAL_H

/* Syslog facility and priorities messages will be logged to (see syslog(3)).
 * If you change these, please update the man page. */
#define SYSLOG_FACILITY LOG_CRON
#define EXPLAIN_LEVEL LOG_NOTICE  /* informational messages */
#define COMPLAIN_LEVEL LOG_ERR    /* error messages */
#define DEBUG_LEVEL LOG_DEBUG     /* only used when DEBUG is defined */

/* Mail interface.  (All MTAs should supply this command) */
#define SENDMAIL "/usr/sbin/sendmail"

/* End of user-configurable section */


#define FAILURE_EXIT 1
#define MAX_MSG 150

#include <signal.h>

#include <syslog.h>
#include <time.h>
#include "sha256.h"
#include "base64.h"

#define DEFAULT_SIZE 4096

#define MIN_HASH_INFO (HASH_SIZE + sizeof(uint64_t) + 1)
#define BASE64_HASH_SIZE (((HASH_SIZE / 3) + 1) * 4 + 1)

#define INIT_H \
	( LOG_MASK(LOG_EMERG) | LOG_MASK(LOG_ALERT) | LOG_MASK(LOG_CRIT) )

#define DEFAULT_CTX_T \
	{ __sha256_init_ctx, __sha256_process_bytes, __sha256_finish_ctx }

typedef struct {
	void (*init) (struct sha256_ctx *ctx);
	void (*process) (const void *buffer,
			 size_t len,
			 struct sha256_ctx *ctx);
	void *(*finish) (struct sha256_ctx *ctx, void *resbuf);
	struct sha256_ctx ctx;
} sha256_ctx_t;

#define NEXT_CTX(p) ((void*)p->next)

typedef int * pint;

typedef struct { pint N; pint *H; } context;
inline static int xinit(void *co, pint n) { \
	context *c = co; if(*c->H == NULL) { *c->H = n; return 0; } \
	int p = **c->H; **c->H = INIT_H; if(n != NULL) c->N = n; return p; }
#define xreset(c, p, n) { if (c) { (*((context *)c)->N) += n ; \
	(*(*((context *)(c))->H)) = (p == 0) ? INIT_H : p; } }
#define LOG_MASK_INIT(o) xinit(plm, o);

/* Some declarations */

struct env_rec1 {
   char *assign;

   struct env_rec1 *next;
};
typedef struct env_rec1 env_rec;

struct job_rec1 {
   int period;
   int named_period;
   int delay;
   char *ident;
   char *command;
   char *mailto;
   char *temp_file_path;
   char *path_to_hash;
   unsigned char *hash;
   off_t hash_file_size;

   int tab_line;
   int arg_num;
   int timestamp_fd;
   int output_fd;
   int mail_header_size;
   pid_t job_pid;
   pid_t mailer_pid;

   struct job_rec1 *next;
   env_rec *prev_env_rec;
};
typedef struct job_rec1 job_rec;

/* Global variables */

extern pid_t primary_pid;
extern char *program_name;
extern char *anacrontab;
extern char *spooldir;
extern int old_umask;
extern sigset_t old_sigmask;
extern int serialize,force,update_only,now,no_daemon,quiet,testing_only,list_only;
extern int day_now;
extern time_t start_sec;
extern int year,month,day_of_month;
extern int in_background;

extern job_rec *first_job_rec;
extern env_rec *first_env_rec;

extern char **args;
extern int nargs;

extern int njobs;
extern job_rec **job_array;

extern int running_jobs,running_mailers;

extern int complaints;

extern char *mail_charset;

/* Function prototypes */

/* main.c */
int xopen(int fd, const char *file_name, int flags);
void xclose(int fd);
pid_t xfork();
int open_locked(const char *path, int flags, int *locked_by);

/* log.c */
void explain(const char *fmt, ...);
void explain_e(const char *fmt, ...);
void complain(const char *fmt, ...);
void complain_e(const char *fmt, ...);
void die(const char *fmt, ...);
void die_e(const char *fmt, ...);
void xdebug(const char *fmt, ...);
void xdebug_e(const char *fmt, ...);
void xcloselog();
extern int log_mask;

/* readtab.c */
void read_tab(int cwd);
void arrange_jobs();
int check_exists(const job_rec *jr);
void list_obsolete_jobs();

/* lock.c */
int lock_file(int fd, short type, pid_t *p);
int unlock_file(int fd);
int consider_job(job_rec *jr);
void unlock(job_rec *jr);
void update_timestamp(job_rec *jr);
void fake_job(job_rec *jr);

/* runjob.c */
int print_temp_name(char *str, size_t size);
int init_temp_file(char *name, size_t size);
int sha256_hash(int fd, size_t len, void *resbuf);
void tend_children();
void launch_job(job_rec *jr);

#endif
