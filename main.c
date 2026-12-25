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


#include <time.h>
#include <stdio.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <string.h>
#include <stdlib.h> /* for exit() */
#include <langinfo.h>
#include <locale.h>
#include <syslog.h>
#include <sys/mman.h>
#include <errno.h>
#include <getopt.h>
#include <endian.h>
#include "global.h"
#include "gregor.h"

pid_t primary_pid;
int day_now;
int year, month, day_of_month;                 /* date anacron started */

char *program_name;
char *anacrontab;
char *spooldir;
int serialize, force, update_only, now,
    no_daemon, quiet, testing_only, list_only; /* command-line options */
char **args;                       /* vector of "job" command-line arguments */
int nargs;                                     /* number of these */
char *defarg = "*";
int in_background;                             /* are we in the background? */
int old_umask;                                 /* umask when started */
sigset_t old_sigmask;                          /* signal mask when started */

job_rec *first_job_rec;
env_rec *first_env_rec;
job_rec sen_job_rec = {0}; /* sentinel job, indicates end of list */
void *null_sen = NULL; /* sentinel to indicate end of list */

char *mail_charset;

time_t start_sec;                       /* time anacron started */
static volatile int got_sigalrm, got_sigchld, got_sigusr1;
int running_jobs, running_mailers;              /* , number of */


#define NULL_SEN { NULL, (void*)&null_sen }

#define NORMAL_MASK(lm) { (*lm) = (LOG_MASK(LOG_EMERG) | LOG_MASK(LOG_ALERT) \
		| LOG_MASK(LOG_CRIT) | LOG_MASK(LOG_ERR) | LOG_MASK(LOG_WARNING) \
		| LOG_MASK(LOG_NOTICE) | LOG_MASK(LOG_INFO)); LOG_MASK_INIT(lm); }
#define VERBOSE_MASK(lm) ((*lm) = ((*lm) | LOG_MASK(LOG_DEBUG)))
#define QUIET_MASK(lm) ((*lm) = ( LOG_MASK(LOG_EMERG) | LOG_MASK(LOG_ALERT) \
			| LOG_MASK(LOG_CRIT) ))

static const char *version = "Anacron " RELEASE "\n"
	   "Copyright (C) 1998  Itai Tzur <itzur@actcom.co.il>\n"
	   "Copyright (C) 1999  Sean 'Shaleh' Perry <shaleh@debian.org>\n"
	   "Copyright (C) 2004  Pascal Hakim <pasc@redellipse.net>\n"
	   "\n"
	   "Mail comments, suggestions and bug reports to <pasc@redellipse.net>."
	   "\n\n";

static env_rec fr = NULL_SEN;

static context lm = NULL_SEN;
static context *plm = &lm;

static void
print_version()
{
	printf("%s", version);
}

static void
print_usage(int is_verbose)
{
	const char *verbose_version = "";
	if(is_verbose)
	{
	    verbose_version = version;
	}

	printf("%sUsage:  anacron [-s] [-f] [-n] [-d] [-q] [-v] [-Q] [-t anacrontab] [-S spooldir] [job] ...\n"
	   "        anacron [-S spooldir] -u [job] ...\n"
	   "        anacron [-V|-h]\n"
	   "        anacron -T [-t anacrontab]\n"
	   "        anacron -H file\n"
	   "        anacron --list-obsolete-timestamp-files [-t anacrontab] [-S spooldir]\n"
	   "\n"
	   " -s  Serialize execution of jobs\n"
	   " -f  Force execution of jobs, even before their time\n"
	   " -n  Run jobs with no delay, implies -s\n"
	   " -d  Don't fork to the background\n"
	   " -q  Suppress stderr messages, only applicable with -d\n"
	   " -u  Update the timestamps without actually running anything\n"
	   " -t  Use this anacrontab\n"
	   " -V  Print version information\n"
	   " -h  Print this message\n"
	   " -v  Enable verbose logging\n"
	   " -Q  Enable quiet syslog\n"
	   " -T  Test an anacrontab\n"
	   " -S  Select a different spool directory\n"
	   " -H  Print Base64 encoded hash of file for anacrontab\n"
	   " -l, --list-obsolete-timestamp-files\n"
	   "     List obsolete timestamp files relative to anacrontab and spooldir\n"
	   "\n"
	   "See the manpage for more details.\n"
	   "\n", verbose_version);
}

int
open_locked(const char *path, int flags, int *locked_by)
{
    int fd = open(path, flags);
    if (fd == -1)
    {
        xdebug("Failed to open path %s, skipping job", path);
        return -1;
    }
    if(0 == lock_file(fd, F_RDLCK, (pid_t*)locked_by))
    {
        xdebug("Failed to lock file");
        close(fd);
        return -1;
    }
    return fd;
}

static int
hash_file(const char *path)
{
    struct stat st;
    uint64_t besize;
    char *rp = realpath(path, NULL);
    if (rp == NULL)
    {
        printf("Error hashing file %s: %s\n", path, strerror(errno));
        return 1;
    }
    int rplen = strlen(rp);

    if(stat(rp, &st) != 0)
    {
        printf("Path to file %s does not exist", rp);
        free(rp);
        return 1;
    }
    besize = htobe64(st.st_size);
    unsigned char *input = calloc(sizeof(uint64_t) + HASH_SIZE + rplen, 1);
    if (input == NULL)
    {
        printf("Failed to allocate memory for hash\n");
        return 1;
    }
    memcpy(input, &besize, sizeof(uint64_t));
    memcpy(&input[sizeof(uint64_t) + HASH_SIZE], rp, rplen);

    if(st.st_size == 0)
    {
        printf("Path to file %s is a zero byte file", rp);
        return 1;
    }
    int locked_by = 0;
    int fd = open_locked(rp, O_RDONLY, &locked_by);
    if (fd == -1)
    {
        return 1;
    }
    if(locked_by != 0)
    {
        printf("%s: may be locked by another process (%d). Hash may change!\n",
           rp, locked_by);
    }

    if(-1 == sha256_hash(fd, st.st_size, &input[sizeof(uint64_t)]))
    {
        printf("Failed to hash file %s\n", rp);
        free(rp);
        unlock_file(fd);
        close(fd);
        return 1;
    }
    free(rp);

    unlock_file(fd);
    close(fd);

    size_t base64len = 4 * (sizeof(uint64_t) + HASH_SIZE + rplen);
    char *base64 = calloc(base64len, 1);
    if(base64 == NULL)
    {
        printf("Failed to allocate memory for base64\n");
        return 1;
    }
    if(-1 == b64_ntop(input, sizeof(uint64_t) + HASH_SIZE + rplen, base64, base64len))
    {
        printf("Failed to base64 encode\n");
        return 1;
    }
    free(input);
    printf("Hash for anacrontab:\n%s\n", base64);
    free(base64);
    return 0;
}

static void
parse_opts(int argc, char *argv[])
/* Parse command-line options */
{
    struct option longopts[] =
    {
        {"list-obsolete-timestamp-files", no_argument, NULL, 'l'},
        {NULL, 0, NULL, 0}
    };
    int opt;
    int is_help = 0;
    int is_verbose = 0;
    int is_quiet = 0;

    quiet = no_daemon = serialize = force = update_only = now = list_only = 0;
    opterr = 0;
    while ((opt = getopt_long(argc, argv, "sfundqt:TS:VhlvQH:", longopts, NULL)) != EOF)
    {
	switch (opt)
	{
	case 's':
	    serialize = 1;
	    break;
	case 'f':
	    force = 1;
	    break;
	case 'u':
	    update_only = 1;
	    break;
	case 'n':
	    now = serialize = 1;
	    break;
	case 'd':
	    no_daemon = 1;
	    break;
	case 'q':
	    quiet = 1;
	    break;
	case 't':
	    anacrontab = strdup(optarg);
	    break;
	case 'T':
	    testing_only = 1;
	    break;
	case 'S':
	    spooldir = strdup(optarg);
	    break;
	case 'V':
	    print_version();
	    exit(0);
	case 'h':
	    is_help = 1;
	    break;
	case 'v':
	    is_verbose = 1;
	    break;
	case 'Q':
	    is_quiet = 1;
	    break;
	case 'H':
	    exit(hash_file(optarg));
	case 'l':
	    list_only = 1;
	    break;
	case '?':
	    fprintf(stderr, "%s: invalid option: %c\n",
		    program_name, optopt);
	    fprintf(stderr, "type: `%s -h' for more information\n",
		    program_name);
	    exit(FAILURE_EXIT);
	}
	}
    if(is_help)
    {
        print_usage(is_verbose);
        exit(0);
    }

    NORMAL_MASK(&log_mask);
    if(is_verbose)
    {
        if(is_quiet)
        {
            print_usage(is_verbose);
            exit(FAILURE_EXIT);
        }
        VERBOSE_MASK(&log_mask);
    }
    if(is_quiet)
    {
        QUIET_MASK(&log_mask);
    }

    if (optind == argc)
    {
	/* no arguments. Equivalent to: `*' */
	nargs = 1;
	args = &defarg;
    }
    else
    {
	nargs = argc - optind;
	args = argv + optind;
    }
}

pid_t
xfork()
/* Like fork(), only never returns on failure */
{
    pid_t pid;

    pid = fork();
    if (pid == -1) die_e("Can't fork");
    return pid;
}

int
xopen(int fd, const char *file_name, int flags)
/* Like open, only it:
 * a) never returns on failure, and
 * b) if "fd" is non-negative, expect the file to open
 *    on file-descriptor "fd".
 */
{
    int rfd;

    rfd = open(file_name, flags);
    if (fd >= 0 && rfd != fd)
	die_e("Can't open %s on file-descriptor %d", file_name, fd);
    else if (rfd < 0)
	die_e("Can't open %s", file_name);
    return rfd;
}

void
xclose(int fd)
/* Like close(), only doesn't return on failure */
{
    if (close(fd)) die_e("Can't close file descriptor %d", fd);
}

static void
go_background()
/* Become a daemon. The foreground process exits successfully. */
{
    pid_t pid;

    /* stdin is already closed */

    if (fclose(stdout)) die_e("Can't close stdout");
    xopen(1, "/dev/null", O_WRONLY);

    if (fclose(stderr)) die_e("Can't close stderr");
    xopen(2, "/dev/null", O_WRONLY);

    pid = xfork();
    if (pid != 0)
    {
	/* parent */
	exit(0);
    }
    else
    {
	/* child */
	primary_pid = getpid();
	if (setsid() == -1) die_e("setsid() error");
	in_background = 1;
    }
}

void
handle_sigalrm(int sig)
{
    got_sigalrm = 1;
}

void
handle_sigchld(int sig)
{
    got_sigchld = 1;
}

void
handle_sigusr1(int sig)
{
    got_sigusr1 = 1;
}

static void
set_signal_handling()
/* We only use SIGALRM, SIGCHLD and SIGUSR1, and we unblock them only
 * in wait_signal().
 */
{
    sigset_t ss;
    struct sigaction sa;

    got_sigalrm = got_sigchld = got_sigusr1 = 0;

    /* block SIGALRM, SIGCHLD and SIGUSR1 */
    if (sigemptyset(&ss) ||
	sigaddset(&ss, SIGALRM) ||
	sigaddset(&ss, SIGCHLD) ||
	sigaddset(&ss, SIGUSR1)) die_e("sigset error");
    if (sigprocmask(SIG_BLOCK, &ss, NULL)) die_e ("sigprocmask error");

    /* setup SIGALRM handler */
    sa.sa_handler = handle_sigalrm;
    sa.sa_mask = ss;
    sa.sa_flags = 0;
    if (sigaction(SIGALRM, &sa, NULL)) die_e("sigaction error");

    /* setup SIGCHLD handler */
    sa.sa_handler = handle_sigchld;
    sa.sa_mask = ss;
    sa.sa_flags = SA_NOCLDSTOP;
    if (sigaction(SIGCHLD, &sa, NULL)) die_e("sigaction error");

    /* setup SIGUSR1 handler */
    sa.sa_handler = handle_sigusr1;
    sa.sa_mask = ss;
    sa.sa_flags = 0;
    if (sigaction(SIGUSR1, &sa, NULL)) die_e("sigaction error");
}

static void
wait_signal()
/* Return after a signal is caught */
{
    sigset_t ss;

    if (sigprocmask(0, NULL, &ss)) die_e("sigprocmask error");
    if (sigdelset(&ss, SIGALRM) ||
	sigdelset(&ss, SIGCHLD) ||
	sigdelset(&ss, SIGUSR1)) die_e("sigset error");
    sigsuspend(&ss);
}

static void
wait_children()
/* Wait until we have no more children (of any kind) */
{
    while (running_jobs > 0 || running_mailers > 0)
    {
	wait_signal();
	if (got_sigchld) tend_children();
	got_sigchld = 0;
	if (got_sigusr1) explain("Received SIGUSR1");
	got_sigusr1 = 0;
    }
}

static void
orderly_termination()
/* Execution is diverted here, when we get SIGUSR1 */
{
    explain("Received SIGUSR1");
    got_sigusr1 = 0;
    wait_children();
    explain("Exited");
    exit(0);
}

static void
xsleep(unsigned int n)
/* Sleep for n seconds, servicing SIGCHLDs and SIGUSR1s in the meantime.
 * If n=0, return immediately.
 */
{
    if (n == 0) return;
    alarm(n);
    do
    {
	wait_signal();
	if (got_sigchld) tend_children();
	got_sigchld = 0;
	if (got_sigusr1) orderly_termination();
    }
    while (!got_sigalrm);
    got_sigalrm = 0;
}

static void
wait_jobs()
/* Wait until there are no running jobs,
 * servicing SIGCHLDs and SIGUSR1s in the meantime.
 */
{
    while (running_jobs > 0)
    {
	wait_signal();
	if (got_sigchld) tend_children();
	got_sigchld = 0;
	if (got_sigusr1) orderly_termination();
    }
}

static void
record_start_time()
{
    struct tm *tm_now;

    start_sec = time(NULL);
    tm_now = localtime(&start_sec);
    year = tm_now->tm_year + 1900;
    month = tm_now->tm_mon + 1;
    day_of_month = tm_now->tm_mday;
    day_now = day_num(year, month, day_of_month);
    if (day_now == -1) die("Invalid date (this is really embarrassing)");
    if (!update_only && !testing_only && !list_only)
	explain("Anacron " RELEASE " started on %04d-%02d-%02d",
		year, month, day_of_month);
}

static int
time_till(job_rec *jr)
/* Return the number of seconds that we have to wait until it's time
 * to start job jr.
 */
{
    unsigned int tj, tn;

    if (now) return 0;
    tn = time(NULL);
    tj = start_sec + jr->delay * 60;
    if (tj < tn) return 0;
    return tj - tn;
}

static void
fake_jobs()
{
    int j;

    j = 0;
    while (job_array[j] != &sen_job_rec)
    {
	fake_job(job_array[j]);
	explain("Updated timestamp for job `%s' to %04d-%02d-%02d",
		job_array[j]->ident, year, month, day_of_month);
	j++;
    }
}

static void
explain_intentions()
{
    int j;

    j = 0;
    while (job_array[j] != &sen_job_rec)
    {
	if (now)
	{
	    explain("Will run job `%s'", job_array[j]->ident);
	}
	else
	{
	    explain("Will run job `%s' in %d min.",
		    job_array[j]->ident, job_array[j]->delay);
	}
	j++;
    }
    if (serialize && j > 0)
	explain("Jobs will be executed sequentially");
}

int
main(int argc, char *argv[])
{
    int j;

    int cwd;
    char *cs;
    njobs = 0;

    anacrontab = NULL;
    spooldir = NULL;

    if((program_name = strrchr(argv[0], '/')) == NULL)
	program_name = argv[0];
    else
	++program_name; /* move pointer to char after '/' */

    /* Get the default locale character set for the mail
     * "Content-Type: ...; charset=" header
     */
    setlocale(LC_CTYPE, "");
    /* "US-ASCII" is preferred to "ANSI_X3.4-1968" in MIME, even
     * though "ANSI_X3.4-1968" is the official charset name. */
    if ((cs = nl_langinfo(CODESET)) && strcmp(cs, "ANSI_X3.4-1968") != 0)
	mail_charset = strdup(cs);
    else
	mail_charset = "US-ASCII";
    setlocale(LC_CTYPE, "C");

    parse_opts(argc, argv);
    first_env_rec = &fr;

    if (anacrontab == NULL)
	anacrontab = strdup(ANACRONTAB);

    if (spooldir == NULL)
	spooldir = strdup(SPOOLDIR);

    if ((cwd = open ("./", O_RDONLY)) == -1) {
	die_e ("Can't save current directory");
    }

    in_background = 0;

    if (chdir(spooldir)) die_e("Can't chdir to %s", spooldir );

    old_umask = umask(0);

    if (sigprocmask(0, NULL, &old_sigmask)) die_e("sigset error");

    if (fclose(stdin)) die_e("Can't close stdin");
    xopen(0, "/dev/null", O_RDONLY);

    if (!no_daemon && !testing_only && !list_only)
	go_background();
    else
	primary_pid = getpid();

    record_start_time();
    read_tab(cwd);
    close(cwd);
    arrange_jobs();

    if (list_only)
    {
    list_obsolete_jobs();
    exit(0);
    }

    if (testing_only)
    {
	if (complaints) exit (1);
	
	exit (0);
    }

    if (update_only)
    {
	fake_jobs();
	exit(0);
    }

    explain_intentions();
    set_signal_handling();
    running_jobs = running_mailers = 0;
    for(j = 0; j < njobs; ++j)
    {
	xsleep(time_till(job_array[j]));
	if (serialize) wait_jobs();
	launch_job(job_array[j]);
    }
    wait_children();
    explain("Normal exit (%d job%s run)", njobs, (njobs == 1 ? "" : "s"));
    exit(0);
}
