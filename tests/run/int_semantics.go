package main

import "fmt"

const big = 9223372036854775807

func id(n int) int { return n }

func main() {
	m := big
	fmt.Println(m+1 == -m-1)
	min := -m - 1
	fmt.Println(min/id(-1), min%id(-1))
	fmt.Println(id(7)/id(-2), id(-7)%id(2))
	fmt.Println(1<<id(63), id(1)<<id(64), id(-8)>>id(70), id(8)>>id(70))
	fmt.Println(0x7f, 0xFF&0x0F, -id(3)&7)
}
