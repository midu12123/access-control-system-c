CC=gcc
CFLAGS= -Wall
LDFLAGS_PSC= -pthread -lrt

OBJS= cmd.o comando.o monitor.o
SCA_SER_OBJS= scaser.o
SCA_CTL_OBJS= scactl.o

cmd: $(OBJS)
	$(CC) -o cmd $(OBJS)

scaser: $(SCA_SER_OBJS)
	$(CC) -o scaser $(SCA_SER_OBJS) $(LDFLAGS_PSC)

scactl: $(SCA_CTL_OBJS)
	$(CC) -o scactl $(SCA_CTL_OBJS) $(LDFLAGS_PSC)

all: cmd scaser scactl

clean:
	rm -f cmd scaser scactl $(OBJS) $(SCA_SER_OBJS) $(SCA_CTL_OBJS)

