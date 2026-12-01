/*
*  myfs.c - Implementacao do sistema de arquivos MyFS
*
*  Autores: SUPER_PROGRAMADORES_C
*  Projeto: Trabalho Pratico II - Sistemas Operacionais
*  Organizacao: Universidade Federal de Juiz de Fora
*  Departamento: Dep. Ciencia da Computacao
*
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "myfs.h"
#include "vfs.h"
#include "inode.h"
#include "util.h"

#define MYFS_ID 1
#define MYFS_MAGIC 0x4D594653 // "MYFS" em hexadecimal (assinatura do sistema)
#define MAX_FILES 32          // Limite de arquivos no diretorio raiz

// Estrutura do Superbloco (guarda as configuracoes gerais do disco formatado)
typedef struct {
	unsigned int magic;             // Assinatura para saber se o disco foi formatado
	unsigned int blockSize;         // Tamanho de cada bloco de dados em bytes
	unsigned int numBlocks;         // Quantidade total de blocos de dados
	unsigned int numInodes;         // Quantidade total de i-nodes disponiveis
	unsigned int bitmapSector;      // Setor onde comeca o mapa de blocos livres
	unsigned int bitmapNumSectors;  // Quantos setores o mapa de blocos ocupa
	unsigned int rootDirSector;     // Setor onde comeca o diretorio raiz
	unsigned int rootDirNumSectors; // Quantos setores o diretorio raiz ocupa
	unsigned int firstDataSector;   // Setor onde comeca a area de dados
} Superblock;

// Entrada do diretorio raiz (liga o nome do arquivo ao numero do seu i-node)
typedef struct {
	unsigned int inUse;                       // 0 = vaga livre, 1 = arquivo existe
	unsigned int inodeNumber;                 // Numero do i-node do arquivo
	char name[MAX_FILENAME_LENGTH + 1];       // Nome do arquivo (ate 255 chars + '\0')
} DirEntry;

// Descritor de arquivo aberto (o "cracha" de cada arquivo aberto na memoria)
typedef struct {
	int inUse;                // 0 = fechado/livre, 1 = aberto
	Disk *disk;               // Disco ao qual o arquivo pertence
	unsigned int inodeNumber; // Numero do i-node do arquivo
	unsigned int cursor;      // Posicao atual (em bytes) para leitura/escrita
} MyFD;

// Variaveis globais do MyFS
static FSInfo myFSInfo;
static Disk *mountedDisk = NULL;
static Superblock sb;
static unsigned char *bitmap = NULL;
static DirEntry rootDir[MAX_FILES];
static MyFD openFiles[MAX_FDS];


//Funcao para verificacao se o sistema de arquivos está ocioso, ou seja,
//se nao ha quisquer descritores de arquivos em uso atualmente. Retorna
//um positivo se ocioso ou, caso contrario, 0.
int myFSIsIdle (Disk *d) {
	for (int i = 0; i < MAX_FDS; i++) {
		if (openFiles[i].inUse && openFiles[i].disk == d) {
			return 0; // Encontrou um arquivo aberto neste disco: nao esta ocioso
		}
	}
	return 1; // Nenhum arquivo aberto: esta ocioso
}

//Funcao para formatacao de um disco com o novo sistema de arquivos
//com tamanho de blocos igual a blockSize. Retorna o numero total de
//blocos disponiveis no disco, se formatado com sucesso. Caso contrario,
//retorna -1.
int myFSFormat (Disk *d, unsigned int blockSize) {
	if (!d || blockSize == 0 || (blockSize % DISK_SECTORDATASIZE) != 0) {
		return -1;
	}

	unsigned long totalSectors = diskGetNumSectors(d);
	unsigned int sectorsPerBlock = blockSize / DISK_SECTORDATASIZE;
	unsigned int inodesPerSector = inodeNumInodesPerSector();

	// Define quantos setores vamos reservar para os i-nodes (3 setores = 24 i-nodes, de 1 a 24)
	unsigned int inodeSectors = 3;
	unsigned int numInodes = inodeSectors * inodesPerSector;

	// Calcula quantos setores o diretorio raiz ocupa
	unsigned int rootDirBytes = MAX_FILES * sizeof(DirEntry);
	unsigned int rootDirNumSectors = (rootDirBytes + DISK_SECTORDATASIZE - 1) / DISK_SECTORDATASIZE;

	// Posicoes de cada area no disco (i-nodes comecam no setor 2)
	unsigned int rootDirSector = inodeAreaBeginSector() + inodeSectors;
	unsigned int bitmapSector = rootDirSector + rootDirNumSectors;

	if (totalSectors <= bitmapSector + sectorsPerBlock) {
		return -1; // Disco pequeno demais para formatar
	}

	unsigned long remainingSectors = totalSectors - bitmapSector;
	unsigned int maxPossibleBlocks = remainingSectors / sectorsPerBlock;
	unsigned int bitsPerSector = DISK_SECTORDATASIZE * 8;
	unsigned int bitmapNumSectors = (maxPossibleBlocks + bitsPerSector - 1) / bitsPerSector;

	if (remainingSectors <= bitmapNumSectors) {
		return -1;
	}

	unsigned int numBlocks = (remainingSectors - bitmapNumSectors) / sectorsPerBlock;
	if (numBlocks == 0) {
		return -1;
	}

	unsigned int firstDataSector = bitmapSector + bitmapNumSectors;

	// 1. Grava o Superbloco no Setor 0
	unsigned char sector[DISK_SECTORDATASIZE];
	memset(sector, 0, DISK_SECTORDATASIZE);
	unsigned int sizeUInt = sizeof(unsigned int);
	ul2char(MYFS_MAGIC,        &sector[0 * sizeUInt]);
	ul2char(blockSize,         &sector[1 * sizeUInt]);
	ul2char(numBlocks,         &sector[2 * sizeUInt]);
	ul2char(numInodes,         &sector[3 * sizeUInt]);
	ul2char(bitmapSector,      &sector[4 * sizeUInt]);
	ul2char(bitmapNumSectors,  &sector[5 * sizeUInt]);
	ul2char(rootDirSector,     &sector[6 * sizeUInt]);
	ul2char(rootDirNumSectors, &sector[7 * sizeUInt]);
	ul2char(firstDataSector,   &sector[8 * sizeUInt]);

	if (diskWriteSector(d, 0, sector) < 0) {
		return -1;
	}

	// 2. Inicializa todos os i-nodes (de 1 ate numInodes)
	for (unsigned int i = 1; i <= numInodes; i++) {
		Inode *in = inodeCreate(i, d);
		if (!in) {
			return -1;
		}
		free(in);
	}

	// 3. Zera os setores do diretorio raiz e do bitmap (tudo livre)
	memset(sector, 0, DISK_SECTORDATASIZE);
	for (unsigned int s = rootDirSector; s < firstDataSector; s++) {
		if (diskWriteSector(d, s, sector) < 0) {
			return -1;
		}
	}

	return (int)numBlocks;
}

// Funcoes auxiliares internas para salvar o bitmap e o diretorio raiz no disco
static int __saveBitmap(Disk *d) {
	if (!d || !bitmap) return -1;
	for (unsigned int i = 0; i < sb.bitmapNumSectors; i++) {
		if (diskWriteSector(d, sb.bitmapSector + i, &bitmap[i * DISK_SECTORDATASIZE]) < 0) {
			return -1;
		}
	}
	return 0;
}

static int __saveRootDir(Disk *d) {
	if (!d) return -1;
	unsigned int bufSize = sb.rootDirNumSectors * DISK_SECTORDATASIZE;
	unsigned char *buf = calloc(1, bufSize);
	if (!buf) return -1;
	memcpy(buf, rootDir, sizeof(rootDir));
	for (unsigned int i = 0; i < sb.rootDirNumSectors; i++) {
		if (diskWriteSector(d, sb.rootDirSector + i, &buf[i * DISK_SECTORDATASIZE]) < 0) {
			free(buf);
			return -1;
		}
	}
	free(buf);
	return 0;
}

//Funcao para montagem/desmontagem do sistema de arquivos, se possível.
//Na montagem (x=1) e' a chance de se fazer inicializacoes, como carregar
//o superbloco na memoria. Na desmontagem (x=0), quaisquer dados pendentes
//de gravacao devem ser persistidos no disco. Retorna um positivo se a
//montagem ou desmontagem foi bem sucedida ou, caso contrario, 0.
int myFSxMount (Disk *d, int x) {
	if (!d) return 0;

	if (x == 1) {
		// Montagem: nao pode montar se ja houver outro disco montado
		if (mountedDisk != NULL) return 0;

		unsigned char sector[DISK_SECTORDATASIZE];
		if (diskReadSector(d, 0, sector) < 0) return 0;

		unsigned int sizeUInt = sizeof(unsigned int);
		char2ul(&sector[0 * sizeUInt], &sb.magic);
		if (sb.magic != MYFS_MAGIC) {
			return 0; // Disco nao esta formatado com MyFS
		}
		char2ul(&sector[1 * sizeUInt], &sb.blockSize);
		char2ul(&sector[2 * sizeUInt], &sb.numBlocks);
		char2ul(&sector[3 * sizeUInt], &sb.numInodes);
		char2ul(&sector[4 * sizeUInt], &sb.bitmapSector);
		char2ul(&sector[5 * sizeUInt], &sb.bitmapNumSectors);
		char2ul(&sector[6 * sizeUInt], &sb.rootDirSector);
		char2ul(&sector[7 * sizeUInt], &sb.rootDirNumSectors);
		char2ul(&sector[8 * sizeUInt], &sb.firstDataSector);

		// Carrega o bitmap para a memoria
		bitmap = malloc(sb.bitmapNumSectors * DISK_SECTORDATASIZE);
		if (!bitmap) return 0;
		for (unsigned int i = 0; i < sb.bitmapNumSectors; i++) {
			if (diskReadSector(d, sb.bitmapSector + i, &bitmap[i * DISK_SECTORDATASIZE]) < 0) {
				free(bitmap);
				bitmap = NULL;
				return 0;
			}
		}

		// Carrega o diretorio raiz para a memoria
		unsigned char *rootBuf = malloc(sb.rootDirNumSectors * DISK_SECTORDATASIZE);
		if (!rootBuf) {
			free(bitmap);
			bitmap = NULL;
			return 0;
		}
		for (unsigned int i = 0; i < sb.rootDirNumSectors; i++) {
			if (diskReadSector(d, sb.rootDirSector + i, &rootBuf[i * DISK_SECTORDATASIZE]) < 0) {
				free(rootBuf);
				free(bitmap);
				bitmap = NULL;
				return 0;
			}
		}
		memcpy(rootDir, rootBuf, sizeof(rootDir));
		free(rootBuf);

		mountedDisk = d;
		return 1;
	} else if (x == 0) {
		// Desmontagem: salva tudo no disco e libera memoria
		if (mountedDisk != d || !myFSIsIdle(d)) return 0;

		if (__saveBitmap(d) < 0) return 0;
		if (__saveRootDir(d) < 0) return 0;

		free(bitmap);
		bitmap = NULL;
		mountedDisk = NULL;
		return 1;
	}

	return 0;
}

// Funcao auxiliar interna para encontrar um i-node livre dentro do limite do disco
static unsigned int __findFreeInode(Disk *d) {
	for (unsigned int n = 1; n <= sb.numInodes; n++) {
		Inode *in = inodeLoad(n, d);
		if (!in) continue;
		int freeFlag = (inodeGetFileType(in) == 0 && inodeGetBlockAddr(in, 0) == 0);
		free(in);
		if (freeFlag) {
			return n;
		}
	}
	return 0; // Nenhum i-node livre
}

//Funcao para abertura de um arquivo, a partir do caminho especificado
//em path, no disco montado especificado em d, no modo Read/Write,
//criando o arquivo se nao existir. Retorna um descritor de arquivo,
//em caso de sucesso. Retorna -1, caso contrario.
int myFSOpen (Disk *d, const char *path) {
	if (!d || d != mountedDisk || !path || path[0] == '\0') {
		return -1;
	}

	// Remove a barra inicial '/', se existir (ex: "/doc1" vira "doc1")
	const char *filename = (path[0] == '/') ? path + 1 : path;

	// Como so temos o diretorio raiz, nao aceitamos outras barras '/' no nome
	if (filename[0] == '\0' || strchr(filename, '/') != NULL || strlen(filename) > MAX_FILENAME_LENGTH) {
		return -1;
	}

	// Procura um descritor de arquivo (cracha) livre na memoria
	int fdIdx = -1;
	for (int i = 0; i < MAX_FDS; i++) {
		if (!openFiles[i].inUse) {
			fdIdx = i;
			break;
		}
	}
	if (fdIdx == -1) return -1;

	// Procura o arquivo no diretorio raiz
	unsigned int inodeNum = 0;
	for (int i = 0; i < MAX_FILES; i++) {
		if (rootDir[i].inUse && strcmp(rootDir[i].name, filename) == 0) {
			inodeNum = rootDir[i].inodeNumber;
			break;
		}
	}

	// Se o arquivo nao existe, cria um novo
	if (inodeNum == 0) {
		int dirSlot = -1;
		for (int i = 0; i < MAX_FILES; i++) {
			if (!rootDir[i].inUse) {
				dirSlot = i;
				break;
			}
		}
		if (dirSlot == -1) return -1; // Diretorio raiz cheio

		inodeNum = __findFreeInode(d);
		if (inodeNum == 0) return -1; // Sem i-nodes livres

		Inode *in = inodeCreate(inodeNum, d);
		if (!in) return -1;
		inodeSetFileType(in, FILETYPE_REGULAR);
		inodeSetFileSize(in, 0);
		inodeSetRefCount(in, 1);
		if (inodeSave(in) < 0) {
			free(in);
			return -1;
		}
		free(in);

		rootDir[dirSlot].inUse = 1;
		rootDir[dirSlot].inodeNumber = inodeNum;
		strcpy(rootDir[dirSlot].name, filename);
		__saveRootDir(d);
	}

	// Preenche o cracha e retorna (descritores comecam em 1)
	openFiles[fdIdx].inUse = 1;
	openFiles[fdIdx].disk = d;
	openFiles[fdIdx].inodeNumber = inodeNum;
	openFiles[fdIdx].cursor = 0;

	return fdIdx + 1;
}
	
// Funcao auxiliar interna para alocar um bloco de dados livre no bitmap
static int __allocBlock(void) {
	if (!bitmap) return -1;
	for (unsigned int b = 0; b < sb.numBlocks; b++) {
		unsigned int byteIdx = b / 8;
		unsigned int bitMask = 1u << (b % 8);
		if ((bitmap[byteIdx] & bitMask) == 0) {
			bitmap[byteIdx] |= bitMask; // Marca como ocupado (1)
			return (int)b;
		}
	}
	return -1; // Disco cheio
}

//Funcao para a leitura de um arquivo, a partir de um descritor de arquivo
//existente. Os dados devem ser lidos a partir da posicao atual do cursor
//e copiados para buf. Terao tamanho maximo de nbytes. Ao fim, o cursor
//deve ter posicao atualizada para que a proxima operacao ocorra a partir
//do próximo byte apos o ultimo lido. Retorna o numero de bytes
//efetivamente lidos em caso de sucesso ou -1, caso contrario.
int myFSRead (int fd, char *buf, unsigned int nbytes) {
	if (fd < 1 || fd > MAX_FDS || !openFiles[fd - 1].inUse || !buf) {
		return -1;
	}
	if (nbytes == 0) return 0;

	Disk *d = openFiles[fd - 1].disk;
	Inode *in = inodeLoad(openFiles[fd - 1].inodeNumber, d);
	if (!in) return -1;

	unsigned int cursor = openFiles[fd - 1].cursor;
	unsigned int fileSize = inodeGetFileSize(in);

	if (cursor >= fileSize) {
		free(in);
		return 0; // Ja chegou ao fim do arquivo
	}

	unsigned int remaining = fileSize - cursor;
	if (nbytes > remaining) {
		nbytes = remaining; // Nao le alem do tamanho do arquivo
	}

	unsigned int bytesRead = 0;
	unsigned char sectorBuf[DISK_SECTORDATASIZE];

	while (bytesRead < nbytes) {
		unsigned int blockIndex = cursor / sb.blockSize;
		unsigned int offsetInBlock = cursor % sb.blockSize;
		unsigned int sectorInBlock = offsetInBlock / DISK_SECTORDATASIZE;
		unsigned int offsetInSector = offsetInBlock % DISK_SECTORDATASIZE;

		unsigned int toRead = DISK_SECTORDATASIZE - offsetInSector;
		if (toRead > nbytes - bytesRead) {
			toRead = nbytes - bytesRead;
		}

		unsigned int blockStartSector = inodeGetBlockAddr(in, blockIndex);
		if (blockStartSector == 0) break;

		if (diskReadSector(d, blockStartSector + sectorInBlock, sectorBuf) < 0) {
			break;
		}

		memcpy(&buf[bytesRead], &sectorBuf[offsetInSector], toRead);
		bytesRead += toRead;
		cursor += toRead;
	}

	openFiles[fd - 1].cursor = cursor;
	free(in);
	return (int)bytesRead;
}

//Funcao para a escrita de um arquivo, a partir de um descritor de arquivo
//existente. Os dados de buf sao copiados para o disco a partir da posição
//atual do cursor e terao tamanho maximo de nbytes. Ao fim, o cursor deve
//ter posicao atualizada para que a proxima operacao ocorra a partir do
//proximo byte apos o ultimo escrito. Retorna o numero de bytes
//efetivamente escritos em caso de sucesso ou -1, caso contrario
int myFSWrite (int fd, const char *buf, unsigned int nbytes) {
	if (fd < 1 || fd > MAX_FDS || !openFiles[fd - 1].inUse || !buf) {
		return -1;
	}
	if (nbytes == 0) return 0;

	Disk *d = openFiles[fd - 1].disk;
	Inode *in = inodeLoad(openFiles[fd - 1].inodeNumber, d);
	if (!in) return -1;

	unsigned int cursor = openFiles[fd - 1].cursor;
	unsigned int fileSize = inodeGetFileSize(in);
	unsigned int sectorsPerBlock = sb.blockSize / DISK_SECTORDATASIZE;
	unsigned int currentBlocks = (fileSize == 0) ? 0 : (fileSize + sb.blockSize - 1) / sb.blockSize;

	unsigned int bytesWritten = 0;
	unsigned char sectorBuf[DISK_SECTORDATASIZE];

	while (bytesWritten < nbytes) {
		unsigned int blockIndex = cursor / sb.blockSize;
		unsigned int offsetInBlock = cursor % sb.blockSize;
		unsigned int sectorInBlock = offsetInBlock / DISK_SECTORDATASIZE;
		unsigned int offsetInSector = offsetInBlock % DISK_SECTORDATASIZE;

		// Se precisar de um novo bloco, aloca no bitmap e adiciona ao i-node
		while (currentBlocks <= blockIndex) {
			int newBlock = __allocBlock();
			if (newBlock < 0) break;
			unsigned int newSectorAddr = sb.firstDataSector + (unsigned int)newBlock * sectorsPerBlock;
			if (inodeAddBlock(in, newSectorAddr) < 0) {
				// Desfaz a marcacao no bitmap se falhar ao adicionar no i-node
				bitmap[newBlock / 8] &= ~(1u << (newBlock % 8));
				break;
			}
			currentBlocks++;
		}
		if (currentBlocks <= blockIndex) break; // Sem espaco no disco

		unsigned int toWrite = DISK_SECTORDATASIZE - offsetInSector;
		if (toWrite > nbytes - bytesWritten) {
			toWrite = nbytes - bytesWritten;
		}

		unsigned int blockStartSector = inodeGetBlockAddr(in, blockIndex);
		unsigned int targetSector = blockStartSector + sectorInBlock;

		// Le o setor atual para preservar os outros bytes caso a escrita seja parcial
		if (offsetInSector != 0 || toWrite != DISK_SECTORDATASIZE) {
			if (diskReadSector(d, targetSector, sectorBuf) < 0) {
				memset(sectorBuf, 0, DISK_SECTORDATASIZE);
			}
		}

		memcpy(&sectorBuf[offsetInSector], &buf[bytesWritten], toWrite);
		if (diskWriteSector(d, targetSector, sectorBuf) < 0) {
			break;
		}

		bytesWritten += toWrite;
		cursor += toWrite;
	}

	openFiles[fd - 1].cursor = cursor;
	if (cursor > fileSize) {
		inodeSetFileSize(in, cursor);
		inodeSave(in);
	}
	__saveBitmap(d);
	free(in);

	return (int)bytesWritten;
}

//Funcao para fechar um arquivo, a partir de um descritor de arquivo
//existente. Retorna 0 caso bem sucedido, ou -1 caso contrario
int myFSClose (int fd) {
	if (fd < 1 || fd > MAX_FDS) return -1;
	int idx = fd - 1;
	if (!openFiles[idx].inUse) return -1;

	openFiles[idx].inUse = 0;
	openFiles[idx].disk = NULL;
	openFiles[idx].inodeNumber = 0;
	openFiles[idx].cursor = 0;
	return 0;
}

//Funcao para abertura de um diretorio, a partir do caminho
//especificado em path, no disco indicado por d, no modo Read/Write,
//criando o diretorio se nao existir. Retorna um descritor de arquivo,
//em caso de sucesso. Retorna -1, caso contrario.
int myFSOpenDir (Disk *d, const char *path) {
	return -1;
}

//Funcao para a leitura de um diretorio, identificado por um descritor
//de arquivo existente. Os dados lidos correspondem a uma entrada de
//diretorio na posicao atual do cursor no diretorio. O nome da entrada
//e' copiado para filename, como uma string terminada em \0 (max 255+1).
//O numero do inode correspondente 'a entrada e' copiado para inumber.
//Retorna 1 se uma entrada foi lida, 0 se fim de diretorio ou -1 caso
//mal sucedido
int myFSReadDir (int fd, char *filename, unsigned int *inumber) {
	return -1;
}

//Funcao para adicionar uma entrada a um diretorio, identificado por um
//descritor de arquivo existente. A nova entrada tera' o nome indicado
//por filename e apontara' para o numero de i-node indicado por inumber.
//Retorna 0 caso bem sucedido, ou -1 caso contrario.
int myFSLink (int fd, const char *filename, unsigned int inumber) {
	return -1;
}

//Funcao para remover uma entrada existente em um diretorio, 
//identificado por um descritor de arquivo existente. A entrada e'
//identificada pelo nome indicado em filename. Retorna 0 caso bem
//sucedido, ou -1 caso contrario.
int myFSUnlink (int fd, const char *filename) {
	return -1;
}

//Funcao para fechar um diretorio, identificado por um descritor de
//arquivo existente. Retorna 0 caso bem sucedido, ou -1 caso contrario.	
int myFSCloseDir (int fd) {
	return -1;
}

//Funcao para instalar seu sistema de arquivos no S.O., registrando-o junto
//ao virtual FS (vfs). Retorna um identificador unico (slot), caso
//o sistema de arquivos tenha sido registrado com sucesso.
//Caso contrario, retorna -1
int installMyFS (void) {
	// Zera a tabela de arquivos abertos
	for (int i = 0; i < MAX_FDS; i++) {
		openFiles[i].inUse = 0;
		openFiles[i].disk = NULL;
		openFiles[i].inodeNumber = 0;
		openFiles[i].cursor = 0;
	}

	// Preenche a ficha de identificacao do nosso sistema de arquivos
	myFSInfo.fsid = MYFS_ID;
	myFSInfo.fsname = "MyFS";
	myFSInfo.isidleFn = myFSIsIdle;
	myFSInfo.formatFn = myFSFormat;
	myFSInfo.xMountFn = myFSxMount;
	myFSInfo.openFn = myFSOpen;
	myFSInfo.readFn = myFSRead;
	myFSInfo.writeFn = myFSWrite;
	myFSInfo.closeFn = myFSClose;
	myFSInfo.opendirFn = myFSOpenDir;
	myFSInfo.readdirFn = myFSReadDir;
	myFSInfo.linkFn = myFSLink;
	myFSInfo.unlinkFn = myFSUnlink;
	myFSInfo.closedirFn = myFSCloseDir;

	// Registra o MyFS no VFS
	return vfsRegisterFS(&myFSInfo);
}
