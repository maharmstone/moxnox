#define major(dev) 0
#define minor(dev) (dev)
#define makedev(maj, min) ((dev_t)(min))
