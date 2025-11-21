[![Review Assignment Due Date](https://classroom.github.com/assets/deadline-readme-button-22041afd0340ce965d47ae6ef1cefeee28c7c493a6346c4f15d667ab976d596c.svg)](https://classroom.github.com/a/0ek2UV58)


## Citations and Resources
### Hashmap 
Documentation link - https://troydhanson.github.io/uthash/

       
Repository link - https://github.com/troydhanson/uthash/



Instructions to run - 

Running Nameserver - 
make clean && make 
./nm_server [ip of choice] [port open to clients] [port for S Servers]


Running Clients - 
make clean && make
./client [nameserver ip] [nameserver port for clients]

Running Storage Servers 

firstly create an empty folder for this particular instance of SS - some_foldername 

make clean && make

./storage_server [nm ip] [nm port for ss] [ss port for nm] [some_foldername] [ss port for client] 


Choose different set of ports for every storage server instance. 
The square brackets are just place holders - do not use any [ or ] brackets while running the programs. 


