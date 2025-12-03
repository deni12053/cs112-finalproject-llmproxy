CC      = gcc
CFLAGS  = -Wall -Wextra -O2 -g
LDFLAGS = -lssl -lcrypto -lcurl

OBJS = proxy.o http.o https.o util.o

all: proxy

proxy: $(OBJS)
	$(CC) $(CFLAGS) -o proxy $(OBJS) $(LDFLAGS)

proxy.o: proxy.c http.h https.h util.h
http.o:  http.c http.h util.h
https.o: https.c https.h util.h
util.o:  util.c util.h

clean:
	rm -f proxy $(OBJS)

.PHONY: all clean
