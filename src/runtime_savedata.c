/* libSceSaveData on host directories:
 *   <user>/savedata/<user id>/<title id>/<dir name>/        files the game writes
 *   <user>/savedata/<user id>/<title id>/<dir name>.sce_sys/ param.bin, icon0.png
 *   <user>/savedata/<user id>/<title id>.memory/memory.dat  SaveDataMemory
 * A mounted directory appears to the guest as /savedata0../savedata15.
 * Metadata lives beside the directory so the guest's own files are untouched. */
#define _GNU_SOURCE
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#endif
#ifndef _WIN32
#include <ftw.h>
#endif

#define ERR_PARAMETER ((int32_t)0x809F0000)
#define ERR_NOT_INITIALIZED ((int32_t)0x809F0001)
#define ERR_NOT_MOUNTED ((int32_t)0x809F0004)
#define ERR_EXISTS ((int32_t)0x809F0007)
#define ERR_NOT_FOUND ((int32_t)0x809F0008)
#define ERR_INTERNAL ((int32_t)0x809F000B)
#define ERR_MOUNT_FULL ((int32_t)0x809F000C)
#define ERR_BAD_MOUNTED ((int32_t)0x809F000D)
#define ERR_INVALID_USER ((int32_t)0x809F0011)
#define ERR_MEMORY_NOT_READY ((int32_t)0x809F0012)
#define MODE_RDONLY 1
#define MODE_CREATE 4
#define MODE_COPY_ICON 16
#define MODE_CREATE2 32
#define SLOTS 16

typedef struct { char data[10]; char pad[6]; } TitleId;
typedef struct { char data[32]; } DirName;
typedef struct { char data[16]; } MountPoint;
typedef struct {
    char title[128], subtitle[128], detail[1024];
    uint32_t user_param; int32_t pad;
    int64_t mtime;
    uint8_t reserved[32];
} Param;
typedef struct { int32_t user; int32_t pad; const TitleId *title; const DirName *dir; const void *fingerprint;
                 uint64_t blocks; uint32_t mode; uint8_t reserved[32]; } Mount1;
typedef struct { int32_t user; int32_t pad; const DirName *dir; uint64_t blocks; uint32_t mode;
                 uint8_t reserved[32]; int32_t pad2; } Mount2;
typedef struct { MountPoint point; uint64_t required_blocks; uint32_t unused, status; uint8_t reserved[28]; int32_t pad; } MountResult;
typedef struct { int32_t user; int32_t pad; const TitleId *title; const DirName *dir; uint32_t unused;
                 uint8_t reserved[32]; int32_t pad2; } Delete;
typedef struct { int32_t user; int32_t pad; const TitleId *title; const DirName *dir; uint32_t key, order;
                 uint8_t reserved[32]; } SearchCond;
typedef struct { uint64_t blocks, free_blocks; uint8_t reserved[32]; } SearchInfo;
typedef struct { uint32_t hits; int32_t pad; DirName *names; uint32_t names_capacity, set_count;
                 Param *params; SearchInfo *infos; uint8_t reserved[12]; int32_t pad2; } SearchResult;
typedef struct { const void *buffer; uint64_t buffer_size, data_size; uint8_t reserved[32]; } Icon;
_Static_assert(sizeof(Param)==1328,"OrbisSaveDataParam layout");
_Static_assert(sizeof(Mount1)==80 && sizeof(Mount2)==64,"OrbisSaveDataMount layouts");
_Static_assert(sizeof(MountResult)==64,"OrbisSaveDataMountResult layout");
_Static_assert(sizeof(SearchCond)==64 && sizeof(SearchResult)==56,"dir name search layouts");

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static int initialized;
static char title_id[16]="UNKNOWN";
static struct { int used; char host[700], meta[700]; } slots[SLOTS];
static char memory_path[720];
static uint64_t memory_size;
static size_t mounts_done, memory_writes;

void runtime_savedata_configure(const char *title) {
    if (title && *title) snprintf(title_id,sizeof(title_id),"%s",title);
}
const char *runtime_savedata_title(void) { return title_id; }

static int make_dirs(const char *path) {
    char buffer[700];
    snprintf(buffer,sizeof(buffer),"%s",path);
    for (char *p=buffer+1;*p;++p) if (*p=='/') { *p=0; mkdir(buffer,0755); *p='/'; }
    return mkdir(buffer,0755) && errno!=EEXIST ? -1 : 0;
}
static void remove_tree(const char *path);
/* Players 2-4 of split screen are guests: their saves go to savedata/guest<N>, emptied the first
 * time the game asks for them in a run, so picking up a second controller makes no lasting profile.
 * Player 1 keeps savedata/1. */
static void root(int32_t user, const char *title, char *out, size_t size) {
    const char *dir=runtime_file_progress_dir();
    if (user>=2 && user<=4) {
        static int emptied[5];
        char guest[700];
        snprintf(guest,sizeof(guest),"%s/savedata/guest%d",dir,user);
        if (!__atomic_exchange_n(&emptied[user],1,__ATOMIC_ACQ_REL)) {
            remove_tree(guest);
            printf("Runtime: savedata: player %d plays as a guest (%s, emptied at start)\n",user,guest);
        }
        snprintf(out,size,"%s/savedata/guest%d/%s",dir,user,title && *title ? title : title_id);
        return;
    }
    snprintf(out,size,"%s/savedata/%d/%s",dir,user,title && *title ? title : title_id);
}
int runtime_savedata_file(const char *dir, const char *name, char *out, size_t size) {
    char base[700];
    struct stat st;
    root(1,NULL,base,sizeof(base));
    if ((size_t)snprintf(out,size,"%s/%s",base,dir)>=size || stat(out,&st) || !S_ISDIR(st.st_mode)) return 0;
    return (size_t)snprintf(out,size,"%s/%s/%s",base,dir,name)<size;
}
static int valid_name(const char *name, size_t max) {
    size_t n=strnlen(name,max);
    if (!n || n==max) return 0;
    for (size_t i=0;i<n;++i) if (name[i]=='/' || name[i]=='\\' || (name[i]=='.' && (i==0 || name[i-1]=='.'))) return 0;
    return 1;
}
/* A whole file replaced in one rename (a crash mid-write keeps the old one; bbport 0.5, #64). */
static int write_atomic(const char *path, const void *data, size_t size) {
    char temp[760]; snprintf(temp,sizeof(temp),"%s.bbtmp",path);
    FILE *f=fopen(temp,"wb");
    if (!f) return -1;
    int ok=fwrite(data,1,size,f)==size && !fflush(f) && !fsync(fileno(f));
    ok=!fclose(f) && ok;
#ifdef _WIN32
    /* The CRT's rename fails when the target exists; MoveFileEx replaces it. */
    if (!ok || !MoveFileExA(temp,path,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) { unlink(temp); return -1; }
#else
    if (!ok || rename(temp,path)) { unlink(temp); return -1; }
#endif
    return 0;
}
static void write_param(const char *meta, const Param *p) {
    char path[700];
    int length=snprintf(path,sizeof(path),"%s/param.bin",meta);
    if (length<0 || length>=(int)sizeof path) return;
    Param copy=*p; copy.mtime=time(NULL);
    write_atomic(path,&copy,sizeof(copy));
}
static int read_param(const char *meta, Param *p) {
    char path[700];
    int length=snprintf(path,sizeof(path),"%s/param.bin",meta);
    memset(p,0,sizeof(*p));
    if (length<0 || length>=(int)sizeof path) return -1;
    FILE *f=fopen(path,"rb");
    if (!f) return -1;
    size_t n=fread(p,sizeof(*p),1,f); fclose(f);
    struct stat st;
    if (!stat(path,&st)) p->mtime=st.st_mtime;
    return n==1 ? 0 : -1;
}
#ifdef _WIN32
static void remove_tree(const char *path) { compat_remove_tree(path); }
#else
static int remove_entry(const char *path, const struct stat *st, int flag, struct FTW *ftw) {
    (void)st; (void)flag; (void)ftw; return remove(path);
}
static void remove_tree(const char *path) { nftw(path,remove_entry,16,FTW_DEPTH|FTW_PHYS); }
#endif

/* Copies of the player's saves, outside every folder the game, the save search and the cloud sync see:
 *   <user>/savedata_backups/<user id>/<title id>/<dir name>-<YYYYmmdd-HHMMSS>[-deleted]/{data,meta}
 * One before the first writable mount of each save in a run, and a save the game deletes is moved
 * there instead of removed. The newest BACKUPS of each save are kept. A player who finds their progress
 * gone (reported after spectating, then closing the game) copies data/ back over <dir name>/. */
#define BACKUPS 5
static int copy_tree(const char *from, const char *to) {
    struct stat st;
    if (stat(from,&st)) return -1;
    if (S_ISDIR(st.st_mode)) {
        if (make_dirs(to)) return -1;
        DIR *d=opendir(from);
        if (!d) return -1;
        int r=0;
        for (struct dirent *e; (e=readdir(d));) {
            size_t n=strlen(e->d_name);
            if (!strcmp(e->d_name,".") || !strcmp(e->d_name,"..") || (n>6 && !strcmp(e->d_name+n-6,".bbtmp"))) continue;
            char a[900], b[900];
            snprintf(a,sizeof(a),"%s/%s",from,e->d_name);
            snprintf(b,sizeof(b),"%s/%s",to,e->d_name);
            if (copy_tree(a,b)) r=-1;
        }
        closedir(d);
        return r;
    }
    FILE *in=fopen(from,"rb");
    if (!in) return -1;
    FILE *out=fopen(to,"wb");
    if (!out) { fclose(in); return -1; }
    enum { CHUNK=65536 };
    char *buffer=malloc(CHUNK); size_t n; int ok=buffer!=NULL;
    while (ok && (n=fread(buffer,1,CHUNK,in))>0) if (fwrite(buffer,1,n,out)!=n) { ok=0; break; }
    ok=!ferror(in) && ok;
    free(buffer);
    fclose(in);
    return !fclose(out) && ok ? 0 : -1;
}
static int backup_base(int32_t user, const char *title, char *out, size_t size) {
    if (user>=2 && user<=4) return -1; /* guests: emptied at every start anyway */
    snprintf(out,size,"%s/savedata_backups/%d/%s",runtime_file_progress_dir(),user,title && *title ? title : title_id);
    return 0;
}
static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a,*(char *const *)b); }
static void prune_backups(const char *base, const char *dir) {
    char *names[64]; size_t count=0, n=strlen(dir);
    DIR *d=opendir(base);
    for (struct dirent *e; d && (e=readdir(d)) && count<64;)
        if (!strncmp(e->d_name,dir,n) && e->d_name[n]=='-') names[count++]=strdup(e->d_name);
    if (d) closedir(d);
    qsort(names,count,sizeof(*names),by_name);
    for (size_t i=0;i<count;++i) {
        if (i+BACKUPS<count) { char path[900]; snprintf(path,sizeof(path),"%s/%s",base,names[i]); remove_tree(path); }
        free(names[i]);
    }
}
/* The folder for a new backup of <dir> (made), or -1. */
static int new_backup(int32_t user, const char *title, const char *dir, const char *suffix, char *out, size_t size) {
    char base[700];
    if (backup_base(user,title,base,sizeof(base))) return -1;
    char stamp[32]; time_t now=time(NULL);
    const struct tm *tm=localtime(&now); /* callers hold lock */
    if (!tm || !strftime(stamp,sizeof(stamp),"%Y%m%d-%H%M%S",tm)) snprintf(stamp,sizeof(stamp),"%lld",(long long)now);
    snprintf(out,size,"%s/%s-%s%s",base,dir,stamp,suffix);
    struct stat st;
    for (int i=2;!stat(out,&st) && i<100;++i) snprintf(out,size,"%s/%s-%s%s-%d",base,dir,stamp,suffix,i);
    return make_dirs(out);
}
static void backup_save_here(int32_t user, const char *title, const char *dir, const char *host, const char *meta) {
    static char done[8][700]; static int count;
    for (int i=0;i<count;++i) if (!strcmp(done[i],host)) return;
    if (count<8) snprintf(done[count++],sizeof(done[0]),"%s",host);
    char to[800], data[900], info[900];
    if (new_backup(user,title,dir,"",to,sizeof(to))) return;
    snprintf(data,sizeof(data),"%s/data",to);
    snprintf(info,sizeof(info),"%s/meta",to);
    int r=copy_tree(host,data);
    copy_tree(meta,info);
    printf("Runtime: save data '%s' %s %s\n",dir,r ? "NOT fully backed up to" : "backed up to",to);
    char base[700];
    if (!backup_base(user,title,base,sizeof(base))) prune_backups(base,dir);
}
/* A deleted save goes to the backups (moved: same disk), copied when it cannot be moved. */
static int keep_deleted_here(int32_t user, const char *title, const char *dir, const char *host, const char *meta, char *to, size_t size) {
    char data[900], info[900];
    if (new_backup(user,title,dir,"-deleted",to,size)) return -1;
    snprintf(data,sizeof(data),"%s/data",to);
    snprintf(info,sizeof(info),"%s/meta",to);
    int r=0;
    if (rename(host,data)) { r=copy_tree(host,data); if (!r) remove_tree(host); }
    if (!r && rename(meta,info)) { copy_tree(meta,info); remove_tree(meta); }
    char base[700];
    if (!backup_base(user,title,base,sizeof(base))) prune_backups(base,dir);
    return r;
}

/* The backups run on a thread of their own, with an ordinary stack: mount and delete come on the game's
 * save threads (SL_SAVE_OPTIONS ... ask 64 KiB), and the copy's buffers and paths there killed v0.8.6 on
 * Linux at the first save (the stack is mapped low with no guard page under it: nothing stopped the
 * overflow, the process hung or crashed). The caller waits for it, holding the lock as before. */
typedef struct {
    int deleting;
    int32_t user;
    const char *title, *dir, *host, *meta;
    char *to; size_t size;
    int result;
} BackupJob;
static void *backup_job(void *argument) {
    BackupJob *job=argument;
    if (job->deleting) job->result=keep_deleted_here(job->user,job->title,job->dir,job->host,job->meta,job->to,job->size);
    else backup_save_here(job->user,job->title,job->dir,job->host,job->meta);
    return NULL;
}
static int run_backup_job(BackupJob *job) {
    pthread_attr_t attr; pthread_t thread;
    job->result=-1;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr,1024*1024);
    const int e=pthread_create(&thread,&attr,backup_job,job);
    pthread_attr_destroy(&attr);
    if (e) { printf("Runtime: save data '%s' not backed up (no thread: %d)\n",job->dir,e); return -1; }
    pthread_join(thread,NULL);
    return 0;
}
static void backup_save(int32_t user, const char *title, const char *dir, const char *host, const char *meta) {
    BackupJob job={0,user,title,dir,host,meta,NULL,0,0};
    run_backup_job(&job);
}
static int keep_deleted(int32_t user, const char *title, const char *dir, const char *host, const char *meta, char *to, size_t size) {
    BackupJob job={1,user,title,dir,host,meta,to,size,0};
    return run_backup_job(&job) ? -1 : job.result;
}

static ABI int32_t save_initialize(const void *param) { (void)param; initialized=1; return 0; }
static ABI int32_t save_terminate(void) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    initialized=0; return 0;
}
static int32_t mount(int32_t user, const char *title, const DirName *dir, uint32_t mode, MountResult *result) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (user<0) return ERR_INVALID_USER;
    if (!dir || !result || !valid_name(dir->data,sizeof(dir->data))) return ERR_PARAMETER;
    char base[600], host[640], meta[680];
    root(user,title,base,sizeof(base));
    snprintf(host,sizeof(host),"%s/%s",base,dir->data);
    snprintf(meta,sizeof(meta),"%s/%s.sce_sys",base,dir->data);
    struct stat st;
    int exists=!stat(host,&st) && S_ISDIR(st.st_mode);
    if ((mode & MODE_CREATE) && exists) return ERR_EXISTS;
    if (!(mode & (MODE_CREATE|MODE_CREATE2)) && !exists) return ERR_NOT_FOUND;
    pthread_mutex_lock(&lock);
    int slot=-1;
    for (int i=0;i<SLOTS;++i) {
        if (slots[i].used && !strcmp(slots[i].host,host)) { pthread_mutex_unlock(&lock); return ERR_BAD_MOUNTED; }
        if (!slots[i].used && slot<0) slot=i;
    }
    if (slot<0) { pthread_mutex_unlock(&lock); return ERR_MOUNT_FULL; }
    /* A replay or a spectated race has someone else's character on the player: what the game saves
     * now goes to a copy, thrown away at the next one (the player's own save stays as it was). */
    int aside=0;
    if (exists && !(mode & MODE_RDONLY) && runtime_replay_keeps_save_aside()) {
        char copy[640], copy_meta[680];
        snprintf(copy,sizeof(copy),"%s/savedata/replay-aside/%s",runtime_file_progress_dir(),dir->data);
        snprintf(copy_meta,sizeof(copy_meta),"%s.sce_sys",copy);
        remove_tree(copy);
        remove_tree(copy_meta);
        if (!copy_tree(host,copy) && !copy_tree(meta,copy_meta)) {
            snprintf(host,sizeof(host),"%s",copy);
            snprintf(meta,sizeof(meta),"%s",copy_meta);
            aside=1;
        }
    }
    if (exists && !aside && !(mode & MODE_RDONLY)) backup_save(user,title,dir->data,host,meta);
    if (!exists && (make_dirs(host) || make_dirs(meta))) { pthread_mutex_unlock(&lock); return ERR_INTERNAL; }
    if (!exists) { Param empty={0}; write_param(meta,&empty); }
    slots[slot].used=1;
    snprintf(slots[slot].host,sizeof(slots[slot].host),"%s",host);
    snprintf(slots[slot].meta,sizeof(slots[slot].meta),"%s",meta);
    memset(result,0,sizeof(*result));
    char point[32];
    snprintf(point,sizeof(point),"/savedata%d",slot&15);
    memcpy(result->point.data,point,strlen(point)+1);
    result->status=exists ? 0 : 1; /* CREATED */
    runtime_file_mount(result->point.data,host);
    ++mounts_done;
    pthread_mutex_unlock(&lock);
    printf("Runtime: save data '%s' mounted at %s (%s%s%s)\n",dir->data,result->point.data,
           exists ? "existing" : "created",(mode & MODE_RDONLY) ? ", read-only" : "",
           aside ? ", a copy: a replay's character is on the player, the own save is kept" : "");
    return 0;
}
static ABI int32_t save_mount(const Mount1 *m, MountResult *result) {
    if (!m) return ERR_PARAMETER;
    return mount(m->user,m->title ? m->title->data : NULL,m->dir,m->mode,result);
}
static ABI int32_t save_mount2(const Mount2 *m, MountResult *result) {
    if (!m) return ERR_PARAMETER;
    return mount(m->user,NULL,m->dir,m->mode,result);
}
static int slot_of(const MountPoint *point) {
    if (!point || strncmp(point->data,"/savedata",9)) return -1;
    int slot=atoi(point->data+9);
    return slot>=0 && slot<SLOTS && slots[slot].used ? slot : -1;
}
static ABI int32_t save_umount(const MountPoint *point) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    pthread_mutex_lock(&lock);
    int slot=slot_of(point);
    if (slot>=0) { runtime_file_unmount(point->data); slots[slot].used=0; }
    pthread_mutex_unlock(&lock);
    if (slot>=0) runtime_reserves_bar_save_closed(); /* its options are read now */
    return slot>=0 ? 0 : ERR_NOT_FOUND;
}
static ABI int32_t save_set_param(const MountPoint *point, uint32_t type, const void *buffer, uint64_t size) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!buffer) return ERR_PARAMETER;
    pthread_mutex_lock(&lock);
    int slot=slot_of(point);
    if (slot<0) { pthread_mutex_unlock(&lock); return ERR_NOT_MOUNTED; }
    Param p; read_param(slots[slot].meta,&p);
    switch (type) {
    case 0: if (size<sizeof(Param)) goto bad; memcpy(&p,buffer,sizeof(p)); break;     /* ALL */
    case 1: snprintf(p.title,sizeof(p.title),"%.*s",(int)size,(const char *)buffer); break;
    case 2: snprintf(p.subtitle,sizeof(p.subtitle),"%.*s",(int)size,(const char *)buffer); break;
    case 3: snprintf(p.detail,sizeof(p.detail),"%.*s",(int)size,(const char *)buffer); break;
    case 4: if (size<4) goto bad; memcpy(&p.user_param,buffer,4); break;
    default: goto bad;
    }
    write_param(slots[slot].meta,&p);
    pthread_mutex_unlock(&lock);
    return 0;
bad:
    pthread_mutex_unlock(&lock);
    return ERR_PARAMETER;
}
static ABI int32_t save_icon(const MountPoint *point, const Icon *icon) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!icon || !icon->buffer) return ERR_PARAMETER;
    pthread_mutex_lock(&lock);
    int slot=slot_of(point);
    int32_t r=ERR_NOT_MOUNTED;
    if (slot>=0) {
        char path[700]; snprintf(path,sizeof(path),"%s/icon0.png",slots[slot].meta);
        r=write_atomic(path,icon->buffer,icon->data_size) ? ERR_INTERNAL : 0;
    }
    pthread_mutex_unlock(&lock);
    return r;
}
static ABI int32_t save_delete(const Delete *d) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!d || !d->dir || !valid_name(d->dir->data,sizeof(d->dir->data))) return ERR_PARAMETER;
    char base[600], host[640], meta[680];
    root(d->user,d->title ? d->title->data : NULL,base,sizeof(base));
    snprintf(host,sizeof(host),"%s/%s",base,d->dir->data);
    snprintf(meta,sizeof(meta),"%s/%s.sce_sys",base,d->dir->data);
    struct stat st;
    if (stat(host,&st)) return ERR_NOT_FOUND;
    char kept[800];
    pthread_mutex_lock(&lock);
    if (keep_deleted(d->user,d->title ? d->title->data : NULL,d->dir->data,host,meta,kept,sizeof(kept))) {
        remove_tree(host);
        remove_tree(meta);
        kept[0]=0;
    }
    pthread_mutex_unlock(&lock);
    if (kept[0]) printf("Runtime: save data '%s' deleted by the game (kept in %s)\n",d->dir->data,kept);
    else printf("Runtime: save data '%s' deleted\n",d->dir->data);
    return 0;
}
/* SQL-LIKE pattern: % any run, _ one character. */
static int like(const char *s, const char *p) {
    if (!*p) return !*s;
    if (*p=='%') { for (;;++s) { if (like(s,p+1)) return 1; if (!*s) return 0; } }
    return *s && (*p=='_' || *p==*s) && like(s+1,p+1);
}
typedef struct { char name[32]; Param param; } Entry;
static uint32_t sort_key, sort_order;
static int compare(const void *a, const void *b) {
    const Entry *x=a, *y=b;
    int c = sort_key==1 ? (x->param.user_param>y->param.user_param)-(x->param.user_param<y->param.user_param)
          : sort_key==3 ? (x->param.mtime>y->param.mtime)-(x->param.mtime<y->param.mtime)
          : strcmp(x->name,y->name);
    return sort_order ? -c : c;
}
static ABI int32_t save_search(const SearchCond *cond, SearchResult *result) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!cond || !result) return ERR_PARAMETER;
    char base[600];
    root(cond->user,cond->title ? cond->title->data : NULL,base,sizeof(base));
    Entry *entries=NULL; size_t count=0, capacity=0;
    DIR *d=opendir(base);
    for (struct dirent *e; d && (e=readdir(d));) {
        size_t n=strlen(e->d_name);
        if (e->d_name[0]=='.' || n>=32 || (n>8 && !strcmp(e->d_name+n-8,".sce_sys"))) continue;
        if (cond->dir && cond->dir->data[0] && !like(e->d_name,cond->dir->data)) continue;
        /* Only the game's saves (a folder with its .sce_sys beside it): the port keeps other things
         * here too (RaceReplay, the replays), which are not saves of the game. */
        char sys[680]; snprintf(sys,sizeof(sys),"%s/%s.sce_sys",base,e->d_name);
        struct stat sys_st;
        if (stat(sys,&sys_st) || !S_ISDIR(sys_st.st_mode)) continue;
        if (count==capacity) { capacity=capacity ? capacity*2 : 16; entries=realloc(entries,capacity*sizeof(*entries)); }
        snprintf(entries[count].name,32,"%s",e->d_name);
        char meta[680]; snprintf(meta,sizeof(meta),"%s/%s.sce_sys",base,e->d_name);
        read_param(meta,&entries[count].param);
        ++count;
    }
    if (d) closedir(d);
    sort_key=cond->key; sort_order=cond->order;
    if (count) qsort(entries,count,sizeof(*entries),compare);
    result->hits=(uint32_t)count;
    uint32_t set=count<result->names_capacity ? (uint32_t)count : result->names_capacity;
    for (uint32_t i=0;i<set;++i) {
        if (result->names) memcpy(result->names[i].data,entries[i].name,32);
        if (result->params) result->params[i]=entries[i].param;
        if (result->infos) { memset(&result->infos[i],0,sizeof(SearchInfo)); result->infos[i].blocks=32768; result->infos[i].free_blocks=16384; }
    }
    result->set_count=set;
    free(entries);
    return 0;
}
/* SaveDataMemory: one fixed-size blob per user/title. */
static ABI int32_t memory_setup(int32_t user, uint64_t size, const Param *param) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!size) return ERR_PARAMETER;
    char base[600], dir[640];
    root(user,NULL,base,sizeof(base));
    snprintf(dir,sizeof(dir),"%s.memory",base);
    if (make_dirs(dir)) return ERR_INTERNAL;
    pthread_mutex_lock(&lock);
    snprintf(memory_path,sizeof(memory_path),"%s/memory.dat",dir);
    FILE *f=fopen(memory_path,"r+b");
    if (!f) f=fopen(memory_path,"w+b");
    int32_t r=ERR_INTERNAL;
    if (f) {
        fseek(f,0,SEEK_END);
        if ((uint64_t)ftell(f)<size && ftruncate(fileno(f),(off_t)size)) goto done;
        memory_size=size; r=0;
    done:
        fclose(f);
    }
    if (!r && param) write_param(dir,param);
    pthread_mutex_unlock(&lock);
    if (!r) printf("Runtime: save data memory ready (%llu bytes)\n",(unsigned long long)size);
    return r;
}
static int32_t memory_io(void *buffer, uint64_t size, int64_t offset, int write) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!buffer || offset<0) return ERR_PARAMETER;
    pthread_mutex_lock(&lock);
    if (!memory_size) { pthread_mutex_unlock(&lock); return ERR_MEMORY_NOT_READY; }
    if ((uint64_t)offset+size>memory_size) { pthread_mutex_unlock(&lock); return ERR_PARAMETER; }
    FILE *f=fopen(memory_path,"r+b");
    int32_t r=ERR_INTERNAL;
    if (f && !fseek(f,offset,SEEK_SET) &&
        (write ? fwrite(buffer,1,size,f) : fread(buffer,1,size,f))==size) r=0;
    if (f) fclose(f);
    if (!r && write) ++memory_writes;
    pthread_mutex_unlock(&lock);
    return r;
}
static ABI int32_t memory_get(int32_t user, void *buffer, uint64_t size, int64_t offset) { (void)user; return memory_io(buffer,size,offset,0); }
static ABI int32_t memory_set(int32_t user, void *buffer, uint64_t size, int64_t offset) { (void)user; return memory_io(buffer,size,offset,1); }

static const RuntimeExport exports[]={
    {"sceSaveDataInitialize",save_initialize}, {"sceSaveDataInitialize2",save_initialize},
    {"sceSaveDataInitialize3",save_initialize}, {"sceSaveDataTerminate",save_terminate},
    {"sceSaveDataMount",save_mount}, {"sceSaveDataMount2",save_mount2}, {"sceSaveDataUmount",save_umount},
    {"sceSaveDataSetParam",save_set_param}, {"sceSaveDataSaveIcon",save_icon}, {"sceSaveDataDelete",save_delete},
    {"sceSaveDataDirNameSearch",save_search},
    {"sceSaveDataSetupSaveDataMemory",memory_setup}, {"sceSaveDataGetSaveDataMemory",memory_get},
    {"sceSaveDataSetSaveDataMemory",memory_set},
};
uintptr_t runtime_savedata_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
void runtime_savedata_report(void) { printf("Runtime: save data mounts=%zu, memory writes=%zu\n",mounts_done,memory_writes); }

