/* K7 on-disk sectors, shared by U-Boot, Linux and the fault tests.
 * Bytes 5..7: confirmed FIT, candidate FIT (255=none), remaining launches.
 * v1 read support permits a staged bootloader-first upgrade. */
#define K7_NONE 255
#define K7_MAX 2
static unsigned int generation(const unsigned char *p)
{
    return get_unaligned_le32(p+8);
}
static int valid(const unsigned char *p)
{
    int i;
    if (memcmp(p,"K7AB",4) || !generation(p) ||
        get_unaligned_le32(p+508)!=crc32(0,p,508)) return 0;
    for (i=12;i<508;i++) if (p[i]) return 0;
    if (p[4]==1) return p[5]<2 && p[6]<2 && !p[7];
    if (p[4]!=2 || p[5]>3) return 0;
    if (p[6]==K7_NONE) return !p[7];
    return p[6]<4 && (p[5]^p[6])==1 && p[7]<=K7_MAX;
}
static int newest(const unsigned char *p)
{
    const unsigned char *q=p+512;
    if (!valid(p)) return valid(q)?1:-1;
    if (!valid(q)) return 0;
    if (generation(p)==generation(q) && memcmp(p,q,512)) return -1;
    return generation(q)>generation(p);
}
static unsigned int stable(const unsigned char *p)
{
    return p[4]==1?p[5]+2*p[6]:p[5];
}
static int pending(const unsigned char *p)
{
    return p[4]==2 && p[6]!=K7_NONE;
}
static int encode_state(unsigned char *out,const unsigned char *old,
                        int base,int trial,int left)
{
    unsigned int n=generation(old);
    if (n==0xffffffffU) return -1;
    memset(out,0,512);
    memcpy(out,"K7AB",4);
    out[4]=2; out[5]=base; out[6]=trial; out[7]=left;
    put_unaligned_le32(n+1,out+8);
    put_unaligned_le32(crc32(0,out,508),out+508);
    return valid(out)?0:-1;
}
/* A new attempt is permitted only after the caller durably saves out. */
static inline int debit(unsigned char *out,const unsigned char *old)
{
    if (!pending(old)) return -1;
    return encode_state(out,old,stable(old),old[7]?old[6]:K7_NONE,
                        old[7]?old[7]-1:0);
}
