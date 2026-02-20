# Zynq-7020 Board support package

That's the manual board support package

The hierachy contains for now 2 folders:

 * *bsp* folder containing all the necessary component to develop
 * *tool* folder, for now un-used, plan to contains tools for docker recipies

# BSP

The BSP contains all the components to deploy on a Zynq target:

 * a first stage bootloader (fsbl) from the xilinx, could be changed to SPL
 * a second stage bootloader (uboot mainline)
 * a kernel (linux mainline)
 * a [boards](bsp/boards) specific folder containing board specifics
 * A [Makefile](bsp/Makefile) that would be use to generate all the components

# Tool

For now, this is a *work-in-progress*<sup>TM</sup>
