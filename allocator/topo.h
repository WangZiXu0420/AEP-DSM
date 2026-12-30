#ifndef TOPO_H
#define TOPO_H

#define NUM_CLIENT 40
#ifdef AEP_SINGLE_NODE
#define NUM_NODE 1
#else
#define NUM_NODE 2
#endif

//index: client number
//val: node number where client at
extern const int CLIENT_TOPO[NUM_CLIENT];

#endif
