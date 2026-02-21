# Zynq-7020 Board support package

That's the manual board support package

The hierachy contains for now 2 folders:

 * *bsp* folder containing all the necessary component to develop
 * *tool* folder, for now un-used, plan to contains tools for docker recipies

# BSP

The BSP contains all the components to deploy on a Zynq target:

 * A first stage bootloader (fsbl) from the xilinx, could be changed to SPL
 * A second stage bootloader (uboot mainline)
 * A kernel (linux mainline)
 * A [boards](bsp/boards) specific folder containing board specifics
 * A [Makefile](bsp/Makefile) that would be use to generate all the components

More information available in the [bsp's README.md](bsp/README.md)

# Tool

For now, this is a *work-in-progress*<sup>TM</sup>
