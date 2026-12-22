/* K7 v1: two sectors spaced 64 KiB apart. Shared between host test and U-Boot. */
static int k7_valid(const unsigned char *p)
{
    return !memcmp(p, "K7AB", 4) && p[4]==1 && p[5]<2 && p[6]<2 &&
           !p[7] && get_unaligned_le32(p+8) &&
           get_unaligned_le32(p+508)==crc32(0,p,508);
}

static int k7_choose(const unsigned char *a,const unsigned char *b)
{
    const unsigned char *s=a;
    if (!k7_valid(a)) {
        if (!k7_valid(b))
            return -1;
        s=b;
    } else if (k7_valid(b)) {
        unsigned int x=get_unaligned_le32(a+8), y=get_unaligned_le32(b+8);
        if (x==y && memcmp(a,b,508))
            return -1;
        if (x<y)
            s=b;
    }
    return s[5]+2*s[6];
}
