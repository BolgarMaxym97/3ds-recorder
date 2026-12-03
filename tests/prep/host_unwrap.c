/* host_unwrap <clip.rpl> <out.r3d>: r3d_unwrap on a PC */
#include "unwrap.h"

int main(int argc, char **argv)
{
    return argc == 3 ? r3d_unwrap(argv[1], argv[2], 0, 0) : 2;
}
