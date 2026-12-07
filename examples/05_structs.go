package main

import "fmt"

type Point struct {
	x, y int
}

type Rect struct {
	min, max Point
}

type Node struct {
	value int
	next  *Node
}

func area(r Rect) int {
	return (r.max.x - r.min.x) * (r.max.y - r.min.y)
}

// Structs are values: the caller's copy is not modified.
func shifted(p Point, dx int) Point {
	p.x += dx
	return p
}

// Through a pointer the original is modified.
func shift(p *Point, dx int) {
	p.x += dx
}

func push(list *Node, v int) *Node {
	n := new(Node)
	n.value = v
	n.next = list
	return n
}

func main() {
	var p Point
	p.x = 1
	p.y = 2
	q := shifted(p, 10)
	fmt.Println(p, q)
	shift(&p, 100)
	fmt.Println(p)

	var r Rect
	r.max.x = 4
	r.max.y = 3
	fmt.Println(r, area(r))

	var list *Node
	for i := 1; i <= 5; i++ {
		list = push(list, i*i)
	}
	total := 0
	for n := list; n != nil; n = n.next {
		fmt.Print(n.value, " ")
		total += n.value
	}
	fmt.Println()
	fmt.Println("total:", total)
	fmt.Println("third:", list.next.next.value)
}
