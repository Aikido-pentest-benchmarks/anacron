/*
    Anacron - run commands periodically
    Copyright (C) 1998  Itai Tzur <itzur@actcom.co.il>
    Copyright (C) 1999  Sean 'Shaleh' Perry <shaleh@debian.org>
 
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


#include <errno.h>
#include <unistd.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <pwd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include "global.h"

static char chars[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
static int name_len;

static int DEFAULT_FLAGS = O_RDONLY;

int
print_temp_name(char *str, size_t size)
{
    char template[] = "/tmp/anacron-%s";
    char suffix[8] = {0};
    int i, d;
    long r;

    for (i = 0; i < sizeof(suffix)-1; i++)
    {
        r= random();
        suffix[i] = chars[r%(sizeof(chars)-1)];
    }
    d = snprintf(str, size, template, suffix);
    if (d < 0) die_e("Can't find a unique temporary filename");
    return d;
}

int
init_temp_file(char *name, size_t size)
{
    unsigned int seed;

    seed = start_sec;
    srandom(seed);

    /* get expected print length */
    name_len = print_temp_name(name, size);

    return name_len;
}

static int
temp_file(job_rec *jr)
/* Open a temporary file and return its file descriptor */
{
    char name[PATH_MAX];
    int fd;
    static int ready = 0;

    if (!ready)
    {
        if (-1 == init_temp_file(name, sizeof(name))) die_e("Can't init temp_file state");
        ready = 1;
    }

    fd = -1;
    do
    {
        if (print_temp_name(name, sizeof(name)) != name_len) continue; /* try again */
        fd = open(name, O_RDWR | O_CREAT | O_EXCL | O_APPEND | O_NOFOLLOW,
            S_IRUSR | S_IWUSR);

    } while (fd == -1 && errno == EEXIST);

    if (fd == -1) die_e("Failed to create and open unique temporary filename");
    jr->temp_file_path = strdup(name);
    fcntl(fd, F_SETFD, 1);    /* set close-on-exec flag */
    return fd;
}

static off_t
file_size(int fd)
/* Return the size of temporary file fd */
{
    struct stat st;

    if (fstat(fd, &st)) die_e("Can't fstat temporary file");
    return st.st_size;
}

static char *
username()
{
    struct passwd *ps;

    ps = getpwuid(geteuid());
    if (ps == NULL) die_e("getpwuid() error");
    return ps->pw_name;
}

static void
xputenv(char *s)
{
    if (putenv(s)) die_e("Can't set the environment");
}

static void
setup_env(const job_rec *jr)
/* Setup the environment for the job according to /etc/anacrontab */
{
    env_rec *er;

    er = first_env_rec;
    if (er == NULL || jr->prev_env_rec == NULL) return;
    xputenv(er->assign);
    while (er != jr->prev_env_rec)
    {
        er = er->next;
        xputenv(er->assign);
    }
}

static int
compare_hash(int hd, const job_rec *jr)
{
    unsigned char hash[HASH_SIZE];
    if (hd == -1 || jr->hash_file_size <= 0 || jr->hash == NULL)
    {
        return -1;
    }
    if(-1 == sha256_hash(hd, jr->hash_file_size, hash))
    {
        xdebug("Failed to hash file, skipping job");
        return -1;
    }
    if(memcmp(hash, jr->hash, sizeof(hash)) != 0)
    {
        xdebug("Hash did not match, skipping job");
        return -1;
    }
    xdebug("hash matched");

    return 1;
}

static void
xwrite(int fd, const char *string)
/* Write (using write()) the string "string" to temporary file "fd".
 * Don't return on failure */
{
    if (write(fd, string, strlen(string)) == -1)
	die_e("Can't write to temporary file");
}

static void
write_common(job_rec *jr, int index)
{
    char hostname[512];
    char *mailto;

    /* get hostname */
    if (gethostname(hostname, 512)) {
      strcpy (hostname,"unknown machine");
    }

    /* Get the destination email address if set, or current user otherwise */
    mailto = getenv("MAILTO");

    if (mailto)
        jr->mailto = mailto;
    else
        jr->mailto = username ();

    /* write mail header */
    if (lseek(jr->output_fd, index, SEEK_SET) == -1) die_e("Can't lseek()");
    xwrite(jr->output_fd, "From: ");
    xwrite(jr->output_fd, "Anacron <");
    xwrite(jr->output_fd, username());
    xwrite(jr->output_fd, ">\n");
    xwrite(jr->output_fd, "To: ");
    if (mailto) {
       xwrite(jr->output_fd, mailto);
    } else {
       xwrite(jr->output_fd, username());
    }
    xwrite(jr->output_fd, "\n");
    xwrite(jr->output_fd, "Subject: Anacron job '");
    xwrite(jr->output_fd, jr->ident);
    xwrite(jr->output_fd, "' on ");
    xwrite(jr->output_fd, hostname);
    xwrite(jr->output_fd, "\n");
    xwrite(jr->output_fd, "Content-Type: text/plain; charset=");
    xwrite(jr->output_fd, mail_charset);
    xwrite(jr->output_fd, "\n\n");
}

static int
open_file(const char *path, int flags, int *lb)
{
    int fd = open_locked(path, flags, lb);
    if (fd != -1 && lb != NULL && *lb != 0)
    {
        explain("File %s may be opened by another process %d", path, *lb);
    }
    return fd;
}

static int
check_header_size(job_rec *jr, off_t expected)
{
    if(expected != jr->mail_header_size)
    {
        /* reset output file */
        jr->mail_header_size = expected;
        unlink(jr->temp_file_path);
        free(jr->temp_file_path);
        return temp_file(jr);
    }
    return 0;
}

static char data[DEFAULT_SIZE] = {0};
static int mailer_change = 0;

static int
message_id_header(int fd, job_rec *jr)
{
    int index = jr->hash_file_size, n = -1, opts = 0;
    /* base64 encoded hash as message-id hdr */
    char b64hash[BASE64_HASH_SIZE] = {0};
    context *ctx = NEXT_CTX(jr);
    /* adjust delay */
    int delay = xinit(ctx, NULL);
    if(check_exists(jr) != 1)
    {
        goto done;
    }
    jr->timestamp_fd = fd;

    fd = jr->output_fd = open_file(jr->path_to_hash, O_RDWR | O_NOFOLLOW, &opts);
    if (fd == -1 || opts <= 1)
    {
        goto fail;
    }

    int temp_fd = check_header_size(jr, jr->hash_file_size);
    if (temp_fd > 0) close(temp_fd);

    if(jr->temp_file_path == NULL)
    {
        goto fail;
    }

    /* validate expected message-id */
    if(1 != compare_hash(fd, jr))
    {
        xdebug("Hash failure\n");
        goto fail;
    }

    write_common(jr, index);

    /* add message-id header */
    if(-1 == b64_ntop(jr->hash, HASH_SIZE, b64hash, BASE64_HASH_SIZE))
    {
        xdebug("Failed to base64 encode\n");
        goto fail;
    }
    xwrite(fd, "Message-ID:");
    xwrite(fd, b64hash);

    /* set mailer command */
    xwrite(fd, data);
    jr->command=data;
    jr->path_to_hash = NULL;

    xwrite(fd, jr->command);
    if (lseek(fd, 0, SEEK_SET) == -1) die_e("Can't lseek()");

    unlock_file(fd);

    mailer_change = 1;
    jr->mail_header_size = file_size(fd);
    return delay;
fail:
    if(fd >= 0)
    {
        unlock_file(fd);
        close(fd);
        fd = 1;
    }
    jr->output_fd = fd;
done:
    unlink(jr->temp_file_path);
    free(jr->temp_file_path);
    jr->temp_file_path = NULL;
    xreset(ctx, delay, n);
    return -1;
}
static void
cleanup_mail(int r, job_rec *jr)
{
    if(r != 1)
    {
        xreset(NEXT_CTX(jr), r, -1);
    }
}
static int
setup_mail(job_rec *jr)
{
    int fd;
    int index = 0;

    /* create temporary file for stdout and stderr of the job */
    fd = jr->output_fd = temp_file(jr);

    if(jr->command != NULL || jr->path_to_hash == NULL)
    {
        write_common(jr, index);

        jr->mail_header_size = file_size(fd);
        return 1;
    }

    /* add hash specific mail headers */
    int r = message_id_header(fd, jr);
    if(r == -1)
    {
        close(fd);
    }
    return r;
}


int
sha256_hash(int fd, size_t len, void *resbuf)
{
    off_t n;
    sha256_ctx_t ctx = DEFAULT_CTX_T;
    ctx.init(&ctx.ctx);

    while (len > 0)
    {
        n = read(fd, data, sizeof(data));
        if (n == -1)
        {
            if (errno == EINTR) continue;
            //error = "Error reading %s for job %s";
            return -1;
        }
        ctx.process(data, n, &ctx.ctx);
        len -= n;
    }

    ctx.finish(&ctx.ctx, resbuf);
    return 1;
}

static int
check_hash(const job_rec *jr)
{
    int hash_result = -1;
    int locked_by = 0;
    if(jr->path_to_hash == NULL)
    {
        /* no hashing required */
        return 1;
    }
    hash_result = check_exists(jr);
    if(hash_result != 1)
    {
        return hash_result;
    }

    int fd = open_file(jr->path_to_hash, DEFAULT_FLAGS, &locked_by);
    if (fd == -1)
    {
        return hash_result;
    }

    hash_result = compare_hash(fd, jr);

    unlock_file(fd);
    close(fd);
    return hash_result;
}

static void
run_job(const job_rec *jr)
/* This is called to start the job, after the fork */
{
    /* setup stdout and stderr */
    xclose(1);
    xclose(2);
    if(-1 == check_hash(jr))
    {
        die("Hash failure, terminating job");
    }
    if (dup2(jr->output_fd, 1) != 1 || dup2(jr->output_fd, 2) != 2)
	die_e("dup2() error");     /* dup2 also clears close-on-exec flag */
    in_background = 0;  /* now, errors will be mailed to the user */
    if (chdir("/")) die_e("Can't chdir to '/'");

    umask(old_umask);
    if (sigprocmask(SIG_SETMASK, &old_sigmask, NULL))
	die_e("sigprocmask error");
    xcloselog();
    execl("/bin/sh", "/bin/sh", "-c", jr->command, (char *)NULL);
    die_e("execl() error");
}

static int
xwait(pid_t pid , int *status)
/* Check if child process "pid" has finished.  If it has, return 1 and its
 * exit status in "*status".  If not, return 0.
 */
{
    pid_t r;

    r = waitpid(pid, status, WNOHANG);
    if (r == -1) die_e("waitpid() error");
    if (r == 0) return 0;
    return 1;
}

static void
launch_mailer(job_rec *jr)
{
    pid_t pid;
    struct stat buf;

    /* Check that we have a way of sending mail. */
    if(stat(SENDMAIL, &buf))
    {
        complain("Can't find sendmail at %s, not mailing output", SENDMAIL);
        return;
    }

    pid = xfork();
    if (pid == 0)
    {
	/* child */
	in_background = 1;
	/* set stdin to the job's output */
	xclose(0);
	if (dup2(jr->output_fd, 0) != 0) die_e("Can't dup2()");
	if (lseek(0, 0, SEEK_SET) != 0) die_e("Can't lseek()");
	umask(old_umask);
	if (sigprocmask(SIG_SETMASK, &old_sigmask, NULL))
	    die_e("sigprocmask error");
	xcloselog();

	/* Here, I basically mirrored the way /usr/sbin/sendmail is called
	 * by cron on a Debian system, except for the "-oem" and "-or0s"
	 * options, which don't seem to be appropriate here.
	 * Hopefully, this will keep all the MTAs happy. */
	execl(SENDMAIL, SENDMAIL, "-FAnacron", "-odi",
	      jr->mailto, (char *)NULL);
	die_e("Can't exec " SENDMAIL);
    }
    /* parent */
    /* record mailer pid */
    jr->mailer_pid = pid;
    running_mailers++;
}

static void
tend_mailer(job_rec *jr, int status)
{
    if (WIFEXITED(status) && WEXITSTATUS(status) != 0)
	complain("Tried to mail output of job `%s', "
		 "but mailer process (" SENDMAIL ") exited with status %d",
		 jr->ident, WEXITSTATUS(status));
    else if (!WIFEXITED(status) && WIFSIGNALED(status))
	complain("Tried to mail output of job `%s', "
		 "but mailer process (" SENDMAIL ") got signal %d",
		 jr->ident, WTERMSIG(status));
    else if (!WIFEXITED(status) && !WIFSIGNALED(status))
	complain("Tried to mail output of job `%s', "
		 "but mailer process (" SENDMAIL ") terminated abnormally"
		 , jr->ident);

    jr->mailer_pid = 0;
    running_mailers--;
}

void
launch_job(job_rec *jr)
{
    int r;
    pid_t pid;

    setup_env(jr);
    r = setup_mail(jr);
    if(r == -1) return;

    pid = xfork();
    if (pid == 0)
    {
        /* child */
        in_background = 1;
        run_job(jr);
        /* execution never gets here */
    }
    /* parent */
    explain("Job `%s' started", jr->ident);
    jr->job_pid = pid;
    running_jobs++;
    cleanup_mail(r, jr);
}

static void
tend_job(job_rec *jr, int status)
/* Take care of a finished job */
{
    int mail_output;
    char *m;

    update_timestamp(jr);
    unlock(jr);
    if (file_size(jr->output_fd) > jr->mail_header_size) mail_output = 1;
    else mail_output = 0;

    m = mail_output ? " (mailing output)" : "";
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
	explain("Job `%s' terminated%s", jr->ident, m);
    else if (WIFEXITED(status))
	explain("Job `%s' terminated (exit status: %d)%s",
		jr->ident, WEXITSTATUS(status), m);
    else if (WIFSIGNALED(status))
	complain("Job `%s' terminated due to signal %d%s",
		 jr->ident, WTERMSIG(status), m);
    else /* is this possible? */
	complain("Job `%s' terminated abnormally%s", jr->ident, m);

    jr->job_pid = 0;
    running_jobs--;
    if (mail_output) launch_mailer(jr);
    if (unlink(jr->temp_file_path)) die_e("Can't unlink temporary file");
    free(jr->temp_file_path);
    jr->temp_file_path = NULL;
    xclose(jr->output_fd);
}

static void
tend_last(job_rec *jr, int status)
{
    if(running_jobs != 1 || !mailer_change || jr == NULL || jr->job_pid == 0) return;
    int delay = xinit(NEXT_CTX(jr), NULL);
    xwait(jr->job_pid, &status);
    tend_job(jr, status);
    xreset(NEXT_CTX(jr), delay, 0);
}


void
tend_children()
/* This is called whenever we get a SIGCHLD.
 * Takes care of zombie children.
 */
{
    int j;
    int status;

    j = 0;
    while (j < njobs)
    {
	if (job_array[j]->mailer_pid != 0 &&
	    xwait(job_array[j]->mailer_pid, &status))
	    tend_mailer(job_array[j], status);
	if (job_array[j]->job_pid != 0 &&
	    xwait(job_array[j]->job_pid, &status))
	    tend_job(job_array[j], status);
	j++;
    }
    tend_last(job_array[j], status);
}
