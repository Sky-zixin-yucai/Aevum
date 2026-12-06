#include "ramfs.h"

#include "vfs.h"

extern unsigned char exec_program_bin[];
extern unsigned int exec_program_bin_len;
extern unsigned char sigtest_program_bin[];
extern unsigned int sigtest_program_bin_len;
extern unsigned char pipetest_program_bin[];
extern unsigned int pipetest_program_bin_len;
extern unsigned char suspendtest_program_bin[];
extern unsigned int suspendtest_program_bin_len;
extern unsigned char sigwaittest_program_bin[];
extern unsigned int sigwaittest_program_bin_len;
extern unsigned char restarttest_program_bin[];
extern unsigned int restarttest_program_bin_len;
extern unsigned char altstacktest_program_bin[];
extern unsigned int altstacktest_program_bin_len;
extern unsigned char stopconttest_program_bin[];
extern unsigned int stopconttest_program_bin_len;
extern unsigned char pgrptest_program_bin[];
extern unsigned int pgrptest_program_bin_len;
extern unsigned char unlinktest_program_bin[];
extern unsigned int unlinktest_program_bin_len;
extern unsigned char renametest_program_bin[];
extern unsigned int renametest_program_bin_len;
extern unsigned char jobctltest_program_bin[];
extern unsigned int jobctltest_program_bin_len;
extern unsigned char faulttest_program_bin[];
extern unsigned int faulttest_program_bin_len;
extern unsigned char vmtest_program_bin[];
extern unsigned int vmtest_program_bin_len;
extern unsigned char ttictest_program_bin[];
extern unsigned int ttictest_program_bin_len;
extern unsigned char waittest_program_bin[];
extern unsigned int waittest_program_bin_len;
extern unsigned char priotest_program_bin[];
extern unsigned int priotest_program_bin_len;
extern unsigned char prioexp_program_bin[];
extern unsigned int prioexp_program_bin_len;
extern unsigned char mixexp_program_bin[];
extern unsigned int mixexp_program_bin_len;

static const char motd[] =
    "Fortuna RV32\n"
    "P2.2 read-only ramfs\n";

static const char readme[] =
    "This image has no block device yet.\n"
    "Files live in kernel .rodata via ramfs.\n";

static const char hello[] =
    "hello from ramfs\n";

void ramfs_init(void)
{
    vfs_init();
    vfs_register("/motd", motd, sizeof(motd) - 1u);
    vfs_register("/README", readme, sizeof(readme) - 1u);
    vfs_register("/hello.txt", hello, sizeof(hello) - 1u);
    vfs_register("/exec", (const char *)exec_program_bin,
                 exec_program_bin_len);
    vfs_register("/sigtest", (const char *)sigtest_program_bin,
                 sigtest_program_bin_len);
    vfs_register("/pipetest", (const char *)pipetest_program_bin,
                 pipetest_program_bin_len);
    vfs_register("/suspendtest", (const char *)suspendtest_program_bin,
                 suspendtest_program_bin_len);
    vfs_register("/sigwaittest", (const char *)sigwaittest_program_bin,
                 sigwaittest_program_bin_len);
    vfs_register("/restarttest", (const char *)restarttest_program_bin,
                 restarttest_program_bin_len);
    vfs_register("/altstacktest", (const char *)altstacktest_program_bin,
                 altstacktest_program_bin_len);
    vfs_register("/stopconttest", (const char *)stopconttest_program_bin,
                 stopconttest_program_bin_len);
    vfs_register("/pgrptest", (const char *)pgrptest_program_bin,
                 pgrptest_program_bin_len);
    vfs_register("/unlinktest", (const char *)unlinktest_program_bin,
                 unlinktest_program_bin_len);
    vfs_register("/renametest", (const char *)renametest_program_bin,
                 renametest_program_bin_len);
    vfs_register("/jobctltest", (const char *)jobctltest_program_bin,
                 jobctltest_program_bin_len);
    vfs_register("/faulttest", (const char *)faulttest_program_bin,
                 faulttest_program_bin_len);
    vfs_register("/vmtest", (const char *)vmtest_program_bin,
                 vmtest_program_bin_len);
    vfs_register("/ttictest", (const char *)ttictest_program_bin,
                 ttictest_program_bin_len);
    vfs_register("/waittest", (const char *)waittest_program_bin,
                 waittest_program_bin_len);
    vfs_register("/priotest", (const char *)priotest_program_bin,
                 priotest_program_bin_len);
    vfs_register("/prioexp", (const char *)prioexp_program_bin,
                 prioexp_program_bin_len);
    vfs_register("/mixexp", (const char *)mixexp_program_bin,
                 mixexp_program_bin_len);
}
