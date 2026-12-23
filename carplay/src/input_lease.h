/* SPDX-FileCopyrightText: 2026 OpenDH Contributors */
/* SPDX-License-Identifier: MPL-2.0 */
#ifndef ARCADE_INPUT_LEASE_H
#define ARCADE_INPUT_LEASE_H
/* Cooperative input loan: another OpenDH app (a game, for example) asks the frontend to
 * release its hard-key grab. The app side is in the DevKit's App Kit; the path and record
 * format are the shared contract. PID + kernel start tick rejects stale/reused PIDs;
 * monotonic expiry bounds a hung borrower. It never uses the emergency marker. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#ifndef ARCADE_INPUT_LEASE_PATH
#define ARCADE_INPUT_LEASE_PATH "/tmp/genesis_arcade_input_lease"
#endif
typedef struct { long pid; unsigned long long start, until; } ai_owner;
static inline unsigned long long ai_now(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) return 0;
    return (unsigned long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static inline unsigned long long ai_start(long pid)
{
    char path[64], buf[2048], *p;
    FILE *f;
    int field;
    snprintf(path, sizeof path, "/proc/%ld/stat", pid);
    f=fopen(path,"r"); if(!f) return 0;
    p=fgets(buf,sizeof buf,f); fclose(f); if(!p) return 0;
    p=strrchr(buf,')'); if(!p || p[1]!=' ') return 0; p+=2;
    for(field=3;field<22;field++) { p=strchr(p,' '); if(!p) return 0; p++; }
    return strtoull(p,NULL,10);
}
static inline int ai_read(const char *path, ai_owner *o)
{
    FILE *f=fopen(path,"r"); int n;
    if(!f) return 0;
    n=fscanf(f,"%ld %llu %llu",&o->pid,&o->start,&o->until); fclose(f);
    return n==3 && o->pid>1 && o->start>0;
}
static inline int ai_valid(void)
{
    ai_owner o;
    unsigned long long now=ai_now();
    return ai_read(ARCADE_INPUT_LEASE_PATH,&o) && now &&
        o.until>now && o.until-now<=905000 &&
        ai_start(o.pid)==o.start && !kill((pid_t)o.pid,0);
}
static inline int ai_same(const ai_owner *a,const ai_owner *b)
{ return a->pid==b->pid && a->start==b->start && a->until==b->until; }
static inline int ai_write(const char *path,const ai_owner *o)
{
    char tmp[256], text[128];
    int fd,n,ok;
    snprintf(tmp,sizeof tmp,"%s.%ld.%llu",path,(long)getpid(),ai_start(getpid()));
    fd=open(tmp,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW,0600); if(fd<0) return -1;
    n=snprintf(text,sizeof text,"%ld %llu %llu\n",o->pid,o->start,o->until);
    ok=write(fd,text,(size_t)n)==n; if(close(fd)) ok=0;
    if(ok && !rename(tmp,path)) return 0;
    unlink(tmp); return -1;
}
static inline int ai_take(void)
{
    ai_owner o;
    if(ai_valid()) return -1;
    o.pid=getpid(); o.start=ai_start(o.pid); o.until=ai_now()+905000;
    if(!o.start) return -1;
    return ai_write(ARCADE_INPUT_LEASE_PATH,&o);
}
static inline void ai_acknowledge(void)
{
    ai_owner o,ack;
    if(ai_read(ARCADE_INPUT_LEASE_PATH,&o) &&
        (!ai_read(ARCADE_INPUT_LEASE_PATH ".ack",&ack) || !ai_same(&o,&ack)))
        (void)ai_write(ARCADE_INPUT_LEASE_PATH ".ack",&o);
}
static inline int ai_wait_ack(int budget_ms)
{
    unsigned long long until=ai_now()+(unsigned)budget_ms;
    ai_owner o,ack;
    struct timespec pause={0,20000000};
    do {
        if(ai_read(ARCADE_INPUT_LEASE_PATH,&o) &&
           ai_read(ARCADE_INPUT_LEASE_PATH ".ack",&ack) && ai_same(&o,&ack)) return 0;
        nanosleep(&pause,NULL);
    } while(ai_now()<until);
    return -1;
}
static inline void ai_release(void)
{
    ai_owner o;
    if(ai_read(ARCADE_INPUT_LEASE_PATH,&o) && o.pid==(long)getpid() && o.start==ai_start(getpid())) {
        unlink(ARCADE_INPUT_LEASE_PATH ".ack");
        unlink(ARCADE_INPUT_LEASE_PATH);
    }
}
#endif
