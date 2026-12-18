/* Host-side BOT simulation for src/msc.c (no hardware).
 * Build: cc -DMSC_HOST_TEST host_test.c ../src/msc.c -o /tmp/msc_test
 * Drives CBW/WRITE packets through msc_out_buf, captures EP5 IN
 * chunks via a USBFS_Endp_DataUp stub, checks CSW + FAT content. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include "../src/msc.h"

volatile uint8_t USBFS_DevConfig = 1;
volatile uint8_t USBFS_Endp_Busy[8];
static uint8_t in_capture[65536];
static uint32_t in_len;
static int failures;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s (line %d)\n", msg, __LINE__); \
                   failures++; } \
    else printf("ok: %s\n", msg); } while (0)

uint8_t USBFS_Endp_DataUp(uint8_t endp, uint8_t *pbuf,
                          uint16_t len, uint8_t mod){
    (void)mod;
    if (USBFS_Endp_Busy[endp]) return 1;
    memcpy(in_capture + in_len, pbuf, len);
    in_len += len;
    USBFS_Endp_Busy[endp] = 1; /* ISR clears on next poll tick */
    return 0;
}
static char log_capture[65536];
static uint32_t log_len;
void msc_cdc_log(const char *s){
    if(strstr(s,"WARNING")||strstr(s,"ERROR")||strstr(s,"detected")||strstr(s,"started"))printf("LOG %s",s);
    uint32_t n = strlen(s);
    if (log_len + n < sizeof(log_capture)) {
        memcpy(log_capture + log_len, s, n);
        log_len += n; log_capture[log_len] = 0;
    }
}
/* Simulated SPI flash: 64MB, erase=FF, program=AND */
static uint8_t *sim_flash;
static int led_result_seen = -1;
void msc_led_result(int pass){ led_result_seen = pass; }
static int prepare_calls;
int prog_flash_prepare(void){ prepare_calls++; return 1; }
static int speed_drop_calls;
int prog_flash_speed_drop(void){ speed_drop_calls++; return 1; }
int prog_flash_recover(void){ return 1; }
int prog_flash_erase4k(uint32_t addr){
    memset(sim_flash + addr, 0xFF, 4096); return 1;
}
static int erase64_calls;
int prog_flash_erase64k(uint32_t addr){
    erase64_calls++;
    memset(sim_flash + (addr & ~0xFFFFu), 0xFF, 65536);
    return 1;
}
static int fault_program_every, fault_program_ctr;
static int fault_read_every, fault_read_ctr;
int prog_flash_program(uint32_t addr, const uint8_t *buf, uint32_t len){
    uint32_t i;
    for (i = 0; i < len; i++) sim_flash[addr + i] &= buf[i];
    if (fault_program_every &&
        ++fault_program_ctr % fault_program_every == 0)
        sim_flash[addr] ^= 0x01u; /* marginal-SPI bit error */
    return 1;
}
int prog_flash_read(uint32_t addr, uint8_t *buf, uint32_t len){
    memcpy(buf, sim_flash + addr, len);
    if (fault_read_every && len == 512 &&
        ++fault_read_ctr % fault_read_every == 0)
        buf[0] ^= 0x01u; /* SPI read glitch */
    return 1;
}
void msc_led_toggle(void){}
/* v3.7 config stubs: record persist/apply calls */
static struct msc_config persisted_cfg;
static int persist_calls, apply_calls;
static uint8_t last_apply_cap;
int cfg_persist(const struct msc_config *cfg){
    persisted_cfg = *cfg; persist_calls++; return 1;
}
void cfg_apply_spi_speed(uint8_t cap){
    apply_calls++; last_apply_cap = cap;
}
static int drive_calls; static uint8_t last_drive_low;
void cfg_apply_drive(uint8_t drive_low){
    drive_calls++; last_drive_low = drive_low;
}

void Delay_Us(uint32_t n){ (void)n; }
uint32_t msc_now_ms(void){ static uint32_t t; return t += 1000u; }

/* Poll until state settles: simulate EP5 IN completion each tick. */
static void pump(int ticks){
    int i;
    for (i = 0; i < ticks; i++) {
        USBFS_Endp_Busy[MSC_EP_IN] = 0;
        msc_poll();
    }
}
static uint32_t tag_ctr = 0x1000;
static void send_cbw(const uint8_t *cb, uint8_t cb_len,
                     uint32_t xfer_len, int dir_in){
    memset(msc_out_buf, 0, 64);
    memcpy(msc_out_buf, "USBC", 4);
    memcpy(msc_out_buf + 4, &tag_ctr, 4);
    memcpy(msc_out_buf + 8, &xfer_len, 4);
    msc_out_buf[12] = dir_in ? 0x80 : 0x00;
    msc_out_buf[14] = cb_len;
    memcpy(msc_out_buf + 15, cb, cb_len);
    in_len = 0;
    msc_out_len = 31;
    msc_out_ready = 1;
    pump(4);
}
/* After data phase, last 13 captured bytes must be a good CSW. */
static int check_csw(uint32_t want_residue, const char *what){
    uint8_t *csw;
    pump(8);
    if (in_len < 13) { printf("FAIL: %s no CSW\n", what); failures++; return 0; }
    csw = in_capture + in_len - 13;
    if (memcmp(csw, "USBS", 4) || csw[12] != 0) {
        printf("FAIL: %s CSW sig/status=%d\n", what, csw[12]);
        failures++; return 0;
    }
    uint32_t residue; memcpy(&residue, csw + 8, 4);
    if (residue != want_residue) {
        printf("FAIL: %s residue=%u want %u\n", what, residue, want_residue);
        failures++; return 0;
    }
    printf("ok: %s CSW pass residue=%u\n", what, residue);
    return 1;
}
static void scsi_read10(uint32_t lba, uint16_t count, uint8_t *out){
    uint8_t cb[10] = {0x28,0,0,0,0,0,0,0,0,0};
    cb[2]=lba>>24; cb[3]=lba>>16; cb[4]=lba>>8; cb[5]=lba;
    cb[7]=count>>8; cb[8]=count;
    send_cbw(cb, 10, (uint32_t)count * 512, 1);
    pump(count * 16 + 16);
    memcpy(out, in_capture, (uint32_t)count * 512);
    check_csw(0, "READ(10)");
}
static void scsi_write10(uint32_t lba, uint16_t count, const uint8_t *data){
    uint8_t cb[10] = {0x2A,0,0,0,0,0,0,0,0,0};
    uint32_t total = (uint32_t)count * 512, off;
    cb[2]=lba>>24; cb[3]=lba>>16; cb[4]=lba>>8; cb[5]=lba;
    cb[7]=count>>8; cb[8]=count;
    send_cbw(cb, 10, total, 0);
    for (off = 0; off < total; off += 64) {
        memcpy(msc_out_buf, data + off, 64);
        msc_out_len = 64;
        msc_out_ready = 1;
        pump(2);
    }
    check_csw(0, "WRITE(10)");
}
static uint8_t jedec[3] = {0xC2,0x20,0x1A};
static uint32_t root_start=69, data_start=77, fat_sec=34;
static uint8_t *filebuf;
static void fill_file(uint32_t n){
  uint32_t i; for(i=0;i<n;i++) filebuf[i]=(uint8_t)((i>>8)*37u+i*11u+(i>>16));
}
static void dir_write(uint32_t cluster, uint32_t size){
  static uint8_t sec[512];
  scsi_read10(root_start,1,sec);
  memset(sec+96,0,32); memcpy(sec+96,"FLASH   ROM",11);
  sec[96+11]=0x20; sec[96+26]=cluster&0xFF; sec[96+27]=(cluster>>8)&0xFF;
  memcpy(sec+96+28,&size,4);
  scsi_write10(root_start,1,sec);
}
/* write FAT chain for clusters [first, first+ncl) ; eoc at end if final */
static void fat_write_chain(uint32_t first, uint32_t ncl, int final){
  static uint8_t fat[34*512];
  uint32_t c;
  /* read current FAT1 */
  uint32_t s; for(s=0;s<fat_sec;s++) scsi_read10(1+s,1,fat+s*512);
  for(c=first;c<first+ncl;c++){
    uint16_t v = (c+1<first+ncl)? (uint16_t)(c+1) : (final?0xFFFF:0x0000);
    fat[c*2]=v&0xFF; fat[c*2+1]=v>>8;
  }
  for(s=0;s<fat_sec;s++) scsi_write10(1+s,1,fat+s*512);
  for(s=0;s<fat_sec;s++) scsi_write10(1+fat_sec+s,1,fat+s*512);
}
static void eject(void){
  uint8_t cb[16]; memset(cb,0,sizeof cb); cb[0]=0x1B; cb[4]=0x02;
  log_len=0; log_capture[0]=0;
  send_cbw(cb,6,0,0); pump(2048); /* non-blocking verify 64MB/64KB=1024 steps */
  check_csw(0,"eject");
  printf("EJECT LOG: %s\n", log_capture);
}
static void verify_flash(uint32_t n, const char*what){
  uint32_t i,bad=0,first=0;
  for(i=0;i<n;i++) if(sim_flash[i]!=filebuf[i]){ if(!bad)first=i; bad++; }
  printf("%s: flash mismatches=%u first=%u\n",what,bad,first);
}
/* Scenario A: dir cluster+size final first, FAT full chain, then data seq */
static void scenA(void){
  uint32_t n=64u*1024*1024, ncl=n/8192, c;
  printf("\n=== A: dir+FAT first, data sequential ===\n");
  memset(sim_flash,0xFF,64u*1024*1024); msc_init(64u*1024*1024,jedec,0);
  dir_write(4,n);
  fat_write_chain(4,ncl,1);
  for(c=0;c<ncl;c++)
    scsi_write10(data_start+(4-2+c)*16,16,filebuf+c*8192);
  eject(); verify_flash(n,"A");
}
/* Scenario B: Windows-like batches: dir size0 cluster4; per 1MB batch:
   allocate FAT for batch, write data, update FAT both, dir size grows */
static void scenB(void){
  uint32_t n=64u*1024*1024, ncl=n/8192, done=0;
  printf("\n=== B: batched FAT+data, dir size grows ===\n");
  memset(sim_flash,0xFF,64u*1024*1024); msc_init(64u*1024*1024,jedec,0);
  dir_write(4,0);
  while(done<ncl){
    uint32_t batch=128; if(batch>ncl-done)batch=ncl-done;
    fat_write_chain(4+done,batch,done+batch>=ncl);
    /* link previous batch end to this batch start */
    if(done){ static uint8_t fat[34*512]; uint32_t s;
      for(s=0;s<fat_sec;s++) scsi_read10(1+s,1,fat+s*512);
      uint32_t pc=4+done-1; fat[pc*2]=(4+done)&0xFF; fat[pc*2+1]=((4+done)>>8)&0xFF;
      for(s=0;s<fat_sec;s++) scsi_write10(1+s,1,fat+s*512);
    }
    uint32_t c; for(c=0;c<batch;c++)
      scsi_write10(data_start+(4-2+done+c)*16,16,filebuf+(done+c)*8192);
    done+=batch;
    dir_write(4,done*8192);
  }
  eject(); verify_flash(n,"B");
}
/* Scenario C: data first (dir cluster0 size0), FAT+dir at end.
   Window overflow expected; see behavior */
static void scenC(void){
  uint32_t n=4u*1024*1024, ncl=n/8192, c;
  printf("\n=== C: 4MB data before FAT/dir ===\n");
  memset(sim_flash,0xFF,64u*1024*1024); msc_init(64u*1024*1024,jedec,0);
  dir_write(0,0);
  for(c=0;c<ncl;c++)
    scsi_write10(data_start+(4-2+c)*16,16,filebuf+c*8192);
  fat_write_chain(4,ncl,1);
  dir_write(4,n);
  eject(); verify_flash(n,"C");
}
/* Scenario D: replace existing file: first copy 670B PASS, replug,
   then 64MB copy reusing clusters starting same cluster 4,
   dir truncated size0 first, FAT chain rebuilt in batches */
static void scenD(void){
  uint32_t n=64u*1024*1024, ncl=n/8192, c;
  printf("\n=== D: replace existing, FAT first then data ===\n");
  memset(sim_flash,0xFF,64u*1024*1024); msc_init(64u*1024*1024,jedec,0);
  dir_write(4,670); fat_write_chain(4,1,1);
  scsi_write10(data_start+2*16,2,filebuf);
  eject(); msc_on_bus_reset();
  /* host deletes/truncates: dir size0, FAT freed, then new copy */
  dir_write(4,0);
  fat_write_chain(4,ncl,1);
  for(c=0;c<ncl;c++)
    scsi_write10(data_start+(4-2+c)*16,16,filebuf+c*8192);
  dir_write(4,n);
  eject(); verify_flash(n,"D");
}
static void scenE(void){
  /* Append RMW: host writes 12KB (cluster4 + half cluster5),
     flushes, then appends: reads cluster5 back to merge,
     gets zeros from us, writes cluster5 back zeroed+new. */
  printf("\n=== E: append read-modify-write cluster ===\n");
  memset(sim_flash,0xFF,64u*1024*1024); msc_init(64u*1024*1024,jedec,0);
  dir_write(4,12288); fat_write_chain(4,2,1);
  scsi_write10(data_start+2*16,24,filebuf); /* 12KB */
  static uint8_t cl[8192];
  scsi_read10(data_start+3*16,16,cl); /* read cluster5 back */
  printf("readback cluster5 first byte=%02X (file=%02X)\n",cl[0],filebuf[8192]);
  memcpy(cl+4096,filebuf+12288,4096);
  scsi_write10(data_start+3*16,16,cl); /* RMW write back */
  dir_write(4,16384);
  eject(); verify_flash(16384,"E");
}
/* Scenario F (v3.12): 64MB sequential, then host rewrites
   1500 sectors with different data (RMW pattern that
   overflowed the old 128-entry CRC delta table on real
   hardware 2026-12-18). Final data must PASS CRC. */
static void scenF(void){
  uint32_t n=64u*1024*1024, ncl=n/8192, c, sec_i;
  printf("\n=== F: 64MB + 1500 sector rewrites ===\n");
  memset(sim_flash,0xFF,64u*1024*1024); msc_init(64u*1024*1024,jedec,0);
  dir_write(4,n);
  fat_write_chain(4,ncl,1);
  for(c=0;c<ncl;c++)
    scsi_write10(data_start+(4-2+c)*16,16,filebuf+c*8192);
  for(sec_i=0;sec_i<1500;sec_i++){
    uint32_t i;
    for(i=0;i<512;i++)
      filebuf[sec_i*512+i] ^= 0x5Au;
    scsi_write10(data_start+2*16+sec_i,1,filebuf+sec_i*512);
  }
  eject();
  CHECK(strstr(log_capture,"rewritten sectors: 1500"),
        "v3.12 rewritten count 1500 logged");
  CHECK(strstr(log_capture,"PASS: programmed + CRC32 verify OK"),
        "v3.12 64MB + 1500 rewrites CRC PASS");
  { uint32_t i,bad=0;
    for(i=0;i<n;i++) if(sim_flash[i]!=filebuf[i]) bad++;
    CHECK(bad==0,"v3.12 flash exact after 1500 rewrites"); }
}

/* Scenario G (v3.13 debug): interleaved rewrites during copy:
   sequential data, every 89 sectors rewrite an earlier sector
   with modified data (~1480 rewrites), some identical, some
   same sector repeatedly. Final image tracked in filebuf. */
static void scenG(void){
  uint32_t n=64u*1024*1024, ncl=n/8192, c, sec, rw=0;
  printf("\n=== G: 64MB interleaved rewrites ===\n");
  memset(sim_flash,0xFF,n); msc_init(n,jedec,0);
  dir_write(4,n); fat_write_chain(4,ncl,1);
  for(c=0;c<ncl;c++){
    scsi_write10(data_start+(4-2+c)*16,16,filebuf+c*8192);
    if(c%6==5 && rw<1480){
      /* rewrite 3 earlier sectors: modified, identical, repeat */
      uint32_t base=(c*16>1000)?(c*16-997):0;
      uint32_t k;
      for(k=0;k<3 && rw<1480;k++){
        sec=base+k*331;
        if(k==0){ uint32_t i; for(i=0;i<512;i++) filebuf[sec*512+i]^=0xA5u; }
        scsi_write10(data_start+2*16+sec,1,filebuf+sec*512);
        rw++;
      }
    }
  }
  printf("host rewrites issued=%u\n",rw);
  eject(); verify_flash(n,"G");
  CHECK(strstr(log_capture,"PASS: programmed + CRC32 verify OK"),"G PASS");
}
/* Scenario H: host RMW merge: write half cluster, READ cluster
   back, merge second half, write full cluster. Interleaved. */
static void scenH(void){
  uint32_t n=8u*1024*1024, ncl=n/8192, c;
  static uint8_t cl[8192];
  printf("\n=== H: RMW merge half clusters ===\n");
  memset(sim_flash,0xFF,64u*1024*1024); msc_init(64u*1024*1024,jedec,0);
  dir_write(4,n); fat_write_chain(4,ncl,1);
  for(c=0;c<ncl;c++){
    if(c%3==0){
      scsi_write10(data_start+(4-2+c)*16,8,filebuf+c*8192);
      scsi_read10(data_start+(4-2+c)*16,16,cl);
      memcpy(cl+4096,filebuf+c*8192+4096,4096);
      scsi_write10(data_start+(4-2+c)*16,16,cl);
    } else {
      scsi_write10(data_start+(4-2+c)*16,16,filebuf+c*8192);
    }
  }
  eject(); verify_flash(n,"H");
  CHECK(strstr(log_capture,"PASS: programmed + CRC32 verify OK"),"H PASS");
}
/* Scenario I: out-of-order clusters within 1MB chunks + rewrites
   of sectors in partially programmed 4KB blocks. */
static void scenI(void){
  uint32_t n=16u*1024*1024, ncl=n/8192, chunk, c;
  printf("\n=== I: out-of-order + partial-block rewrites ===\n");
  memset(sim_flash,0xFF,64u*1024*1024); msc_init(64u*1024*1024,jedec,0);
  dir_write(4,n); fat_write_chain(4,ncl,1);
  for(chunk=0;chunk<ncl/128;chunk++){
    for(c=128;c-- >0;){
      uint32_t cl2=chunk*128+c;
      /* write only first half of cluster first */
      scsi_write10(data_start+(4-2+cl2)*16,8,filebuf+cl2*8192);
    }
    for(c=0;c<128;c++){
      uint32_t cl2=chunk*128+c;
      /* rewrite a sector in first half with modified data,
         then write second half */
      uint32_t sec=cl2*16+3, i;
      for(i=0;i<512;i++) filebuf[sec*512+i]^=0x3Cu;
      scsi_write10(data_start+2*16+sec,1,filebuf+sec*512);
      scsi_write10(data_start+(4-2+cl2)*16+8,8,filebuf+cl2*8192+4096);
    }
  }
  eject(); verify_flash(n,"I");
  CHECK(strstr(log_capture,"PASS: programmed + CRC32 verify OK"),"I PASS");
}

/* Scenario J (v3.13): marginal SPI: occasional program bit
 * errors + read glitches during copy with interleaved
 * rewrites. Post-program readback compare must catch,
 * retry at dropped speed, and PASS with exact flash. */
static void scenJ(void){
  uint32_t n=8u*1024*1024, ncl=n/8192, c;
  printf("\n=== J: program/read fault injection ===\n");
  memset(sim_flash,0xFF,64u*1024*1024); msc_init(64u*1024*1024,jedec,0);
  dir_write(4,n); fat_write_chain(4,ncl,1);
  fault_program_every=997; fault_read_every=613;
  speed_drop_calls=0;
  for(c=0;c<ncl;c++){
    scsi_write10(data_start+(4-2+c)*16,16,filebuf+c*8192);
    if(c%16==15 && c>=16){
      uint32_t sec=(c-8)*16+5, i;
      for(i=0;i<512;i++) filebuf[sec*512+i]^=0x5Au;
      scsi_write10(data_start+2*16+sec,1,filebuf+sec*512);
    }
  }
  fault_program_every=0; fault_read_every=0;
  eject(); verify_flash(n,"J");
  CHECK(strstr(log_capture,"PASS: programmed + CRC32 verify OK"),"J PASS despite faults");
  CHECK(speed_drop_calls>0,"J speed dropped on data error");
  { uint32_t i,bad=0; for(i=0;i<n;i++) if(sim_flash[i]!=filebuf[i]) bad++;
    CHECK(bad==0,"J flash exact"); }
}
/* Scenario K (v3.13): corrupt MB5 after a clean copy;
 * verify must localize first bad MB. */
static void scenK(void){
  uint32_t n=8u*1024*1024, ncl=n/8192, c;
  printf("\n=== K: per-MB localization ===\n");
  memset(sim_flash,0xFF,64u*1024*1024); msc_init(64u*1024*1024,jedec,0);
  dir_write(4,n); fat_write_chain(4,ncl,1);
  for(c=0;c<ncl;c++)
    scsi_write10(data_start+(4-2+c)*16,16,filebuf+c*8192);
  sim_flash[5u*1024*1024+123] ^= 0xFFu;
  eject();
  CHECK(strstr(log_capture,"first bad MB=5"),"K first bad MB=5");
  CHECK(strstr(log_capture,"bad MBs=1"),"K bad MBs=1");
  CHECK(strstr(log_capture,"FAIL: CRC32 mismatch"),"K FAIL mismatch");
}
int main(int argc,char**argv){
  sim_flash=malloc(64u*1024*1024);
  filebuf=malloc(64u*1024*1024);
  fill_file(64u*1024*1024);
  int which=argc>1?argv[1][0]:'A';
  if(which=='A')scenA(); else if(which=='B')scenB();
  else if(which=='C')scenC(); else if(which=='D')scenD();
  else if(which=='F')scenF(); else if(which=='G')scenG();
  else if(which=='H')scenH(); else if(which=='I')scenI();
  else if(which=='J')scenJ(); else if(which=='K')scenK(); else scenE();
  printf("failures=%d\n",failures);
  return 0;
}
