BOARD_NAME=myir-z7020

# the XSA output file
BOARD_XSA_FILE_NAME=milan_test_bring_up.xsa

# generic path folder for bsp
BOARD_FOLDER_PATH=boards

# path where is located the XSA file
BOARD_XSD_PATH=$(BOARD_FOLDER_PATH)/$(BOARD_NAME)/$(BOARD_XSA_FILE_NAME)

# path where the extracted XSA's files will land
BOARD_FOLDER_FSBL_BSP=$(BOARD_FOLDER_PATH)/$(BOARD_NAME)/fsbl_bsp

# path where the extracted XSA's files will land
BOARD_FOLDER_FSBL_BSP_BASE=$(BOARD_FOLDER_PATH)/$(BOARD_NAME)/fsbl_base
